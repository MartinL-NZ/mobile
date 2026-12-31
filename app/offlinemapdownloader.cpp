/***************************************************************************
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 ***************************************************************************/

#include "offlinemapdownloader.h"

#include <QAbstractNetworkCache>
#include <QNetworkReply>
#include <QUrl>

#include "qgsapplication.h"
#include "qgsauthmanager.h"
#include "qgscoordinatetransform.h"
#include "qgsdatasourceuri.h"
#include "qgsexception.h"
#include "qgsnetworkaccessmanager.h"
#include "qgsrasterlayer.h"
#include "qgstiles.h"
#include "qgsvectortiledataprovider.h"
#include "qgsvectortilelayer.h"

#include "coreutils.h"
#include "offlinemapcache.h"

static constexpr int PARALLEL_REQUESTS = 6;
static constexpr int SUGGESTED_TILES = 1500;
static constexpr int MAX_FAILED_IN_ROW = 20;
static constexpr int MAX_NOT_STORED = 10;
static constexpr double AVERAGE_TILE_SIZE = 30 * 1024;
static constexpr int DEFAULT_RASTER_MAX_ZOOM = 18; // the same as in QGIS

OfflineMapDownloader::OfflineMapDownloader( QObject *parent )
  : QObject( parent )
{
}

bool OfflineMapDownloader::running() const
{
  return mRunning;
}

double OfflineMapDownloader::progress() const
{
  return mTotal > 0 ? static_cast<double>( mDone ) / mTotal : 0;
}

OfflineMapDownloader::TileSource OfflineMapDownloader::tileSource( QgsMapLayer *layer )
{
  TileSource source;
  if ( !layer || !layer->isValid() )
    return source;

  if ( const QgsVectorTileLayer *vectorTileLayer = qobject_cast<QgsVectorTileLayer *>( layer ) )
  {
    // local files (MBTiles, VTPK) do not support async requests
    const QgsVectorTileDataProvider *provider = qobject_cast<const QgsVectorTileDataProvider *>( vectorTileLayer->dataProvider() );
    source.isValid = provider && provider->supportsAsync() && !QUrl( provider->sourcePath() ).isLocalFile();
    source.url = provider ? provider->sourcePath() : QString();
    source.minZoom = vectorTileLayer->sourceMinZoom();
    source.maxZoom = vectorTileLayer->sourceMaxZoom();
  }
  else if ( qobject_cast<QgsRasterLayer *>( layer ) && layer->providerType() == QLatin1String( "wms" ) )
  {
    QgsDataSourceUri uri;
    uri.setEncodedUri( layer->source() );
    source.url = uri.param( QStringLiteral( "url" ) );
    source.isRaster = true;
    source.isValid = uri.param( QStringLiteral( "type" ) ) == QLatin1String( "xyz" ) && !QUrl( source.url ).isLocalFile();
    if ( uri.hasParam( QStringLiteral( "zmin" ) ) )
      source.minZoom = uri.param( QStringLiteral( "zmin" ) ).toInt();
    source.maxZoom = uri.hasParam( QStringLiteral( "zmax" ) ) ? uri.param( QStringLiteral( "zmax" ) ).toInt() : DEFAULT_RASTER_MAX_ZOOM;
  }

  return source;
}

bool OfflineMapDownloader::isTileLayer( QgsMapLayer *layer )
{
  return tileSource( layer ).isValid;
}

bool OfflineMapDownloader::isForbiddenUrl( const QString &url )
{
  // https://operations.osmfoundation.org/policies/tiles/
  const QString host = QUrl( url ).host().toLower();
  return host == QLatin1String( "tile.openstreetmap.org" ) || host.endsWith( QLatin1String( ".tile.openstreetmap.org" ) );
}

bool OfflineMapDownloader::isDownloadForbidden( QgsMapLayer *layer )
{
  return isForbiddenUrl( tileSource( layer ).url );
}

int OfflineMapDownloader::minimumZoom( QgsMapLayer *layer )
{
  return tileSource( layer ).minZoom;
}

int OfflineMapDownloader::maximumZoom( QgsMapLayer *layer )
{
  return tileSource( layer ).maxZoom;
}

static QgsTileMatrix tileMatrix( QgsMapLayer *layer, int zoom )
{
  if ( QgsVectorTileLayer *vectorTileLayer = qobject_cast<QgsVectorTileLayer *>( layer ) )
    return vectorTileLayer->tileMatrixSet().tileMatrix( zoom );

  return QgsTileMatrix::fromWebMercator( zoom );
}

QgsRectangle OfflineMapDownloader::layerExtent( QgsMapLayer *layer, InputMapSettings *mapSettings )
{
  if ( !mapSettings || !isTileLayer( layer ) )
    return QgsRectangle();

  const QgsCoordinateReferenceSystem tilesCrs = tileMatrix( layer, maximumZoom( layer ) ).crs();
  QgsCoordinateTransform transform( mapSettings->destinationCrs(), tilesCrs, mapSettings->transformContext() );
  transform.setBallparkTransformsAreAppropriate( true );
  try
  {
    return transform.transformBoundingBox( mapSettings->visibleExtent() );
  }
  catch ( const QgsCsException & )
  {
    CoreUtils::log( QStringLiteral( "Offline maps" ), QStringLiteral( "Could not transform the map extent" ) );
    return QgsRectangle();
  }
}

static double tilesInRange( const QgsTileRange &range )
{
  if ( !range.isValid() )
    return 0;

  return ( range.endColumn() - range.startColumn() + 1.0 ) * ( range.endRow() - range.startRow() + 1.0 );
}

double OfflineMapDownloader::tileCount( QgsMapLayer *layer, InputMapSettings *mapSettings, int maxZoom )
{
  const QgsRectangle extent = layerExtent( layer, mapSettings );
  if ( extent.isEmpty() )
    return 0;

  double count = 0;
  for ( int zoom = minimumZoom( layer ); zoom <= qMin( maxZoom, maximumZoom( layer ) ); ++zoom )
    count += tilesInRange( tileMatrix( layer, zoom ).tileRangeFromExtent( extent ) );

  return count;
}

int OfflineMapDownloader::suggestedZoom( QgsMapLayer *layer, InputMapSettings *mapSettings )
{
  int zoom = maximumZoom( layer );
  while ( zoom > minimumZoom( layer ) && tileCount( layer, mapSettings, zoom ) > SUGGESTED_TILES )
    --zoom;

  return zoom;
}

bool OfflineMapDownloader::isAllowedCount( double tileCount )
{
  // a new download must not push out most of the maps stored before
  return tileCount > 0 && tileCount <= MAX_TILES && estimatedSize( tileCount ) <= OfflineMapCache::sizeLimit() / 2.0;
}

double OfflineMapDownloader::estimatedSize( double tileCount )
{
  return tileCount * AVERAGE_TILE_SIZE;
}

QString OfflineMapDownloader::rasterTileUrl( const QString &urlTemplate, int zoom, int column, int row )
{
  // see QgsWmsSettings::parseUri() and QgsWmsProvider::createTileRequestsXYZ()
  QString url = urlTemplate;
  if ( url.contains( QLatin1String( "{q}" ) ) )
  {
    QString quadKey;
    for ( int i = zoom; i > 0; --i )
    {
      const int mask = 1 << ( i - 1 );
      quadKey += QChar( '0' + ( ( column & mask ) ? 1 : 0 ) + ( ( row & mask ) ? 2 : 0 ) );
    }
    url.replace( QLatin1String( "{q}" ), quadKey );
  }

  url.replace( QLatin1String( "{x}" ), QString::number( column ), Qt::CaseInsensitive );
  if ( url.contains( QLatin1String( "{-y}" ) ) )
    url.replace( QLatin1String( "{-y}" ), QString::number( ( 1 << zoom ) - row - 1 ), Qt::CaseInsensitive );
  else
    url.replace( QLatin1String( "{y}" ), QString::number( row ), Qt::CaseInsensitive );
  url.replace( QLatin1String( "{z}" ), QString::number( zoom ), Qt::CaseInsensitive );
  url.replace( QLatin1String( "{usage}" ), QLatin1String( "view" ) );
  return url;
}

QList<QNetworkRequest> OfflineMapDownloader::createRequests( QgsMapLayer *layer, const QgsRectangle &extent, int maxZoom )
{
  QList<QNetworkRequest> requests;

  const TileSource source = tileSource( layer );
  QgsVectorTileLayer *vectorTileLayer = qobject_cast<QgsVectorTileLayer *>( layer );

  QgsDataSourceUri uri;
  uri.setEncodedUri( layer->source() );

  // from the least detailed, so that there is something to show if the download does not finish
  for ( int zoom = source.minZoom; zoom <= qMin( maxZoom, source.maxZoom ); ++zoom )
  {
    const QgsTileRange range = tileMatrix( layer, zoom ).tileRangeFromExtent( extent );
    if ( !range.isValid() )
      continue;

    for ( int row = range.startRow(); row <= range.endRow(); ++row )
    {
      for ( int column = range.startColumn(); column <= range.endColumn(); ++column )
      {
        if ( vectorTileLayer )
        {
          const QgsVectorTileDataProvider *provider = qobject_cast<const QgsVectorTileDataProvider *>( vectorTileLayer->dataProvider() );
          requests << provider->tileRequests( vectorTileLayer->tileMatrixSet(), QgsTileXYZ( column, row, zoom ), Qgis::RendererUsage::View );
          continue;
        }

        QNetworkRequest request( QUrl( rasterTileUrl( source.url, zoom, column, row ) ) );
        request.setRawHeader( "Accept", "*/*" );
        request.setAttribute( QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::PreferCache );
        request.setAttribute( QNetworkRequest::CacheSaveControlAttribute, true );

        uri.httpHeaders().updateNetworkRequest( request );
        if ( !uri.authConfigId().isEmpty() )
          QgsApplication::authManager()->updateNetworkRequest( request, uri.authConfigId() );
        else if ( !uri.username().isEmpty() || !uri.password().isEmpty() )
          request.setRawHeader( "Authorization", "Basic " + QStringLiteral( "%1:%2" ).arg( uri.username(), uri.password() ).toUtf8().toBase64() );

        requests << request;
      }
    }
  }

  return requests;
}

void OfflineMapDownloader::downloadArea( QgsMapLayer *layer, InputMapSettings *mapSettings, int maxZoom )
{
  if ( mRunning || !isTileLayer( layer ) || isDownloadForbidden( layer ) )
    return;

  if ( !isAllowedCount( tileCount( layer, mapSettings, maxZoom ) ) )
  {
    emit failed( tr( "The area is too large, zoom in or choose less detail" ) );
    return;
  }

  download( createRequests( layer, layerExtent( layer, mapSettings ), maxZoom ) );
}

void OfflineMapDownloader::download( const QList<QNetworkRequest> &requests )
{
  if ( mRunning || requests.isEmpty() )
    return;

  if ( OfflineMapCache::isStoredDataOnly() )
  {
    emit failed( tr( "Maps can't be downloaded while you are offline or using saved maps only" ) );
    return;
  }

  CoreUtils::log( QStringLiteral( "Offline maps" ), QStringLiteral( "Downloading %1 tiles" ).arg( requests.count() ) );

  mQueue = requests;
  mTotal = static_cast<int>( requests.count() );
  mDone = 0;
  mStored = 0;
  mNotStored = 0;
  mFailed = 0;
  mFailedInRow = 0;
  mRunning = true;
  emit runningChanged();
  emit progressChanged();

  startNextRequests();
}

void OfflineMapDownloader::startNextRequests()
{
  while ( mReplies.count() < PARALLEL_REQUESTS && !mQueue.isEmpty() )
  {
    QNetworkReply *reply = QgsNetworkAccessManager::instance()->get( mQueue.takeFirst() );
    mReplies.insert( reply );
    connect( reply, &QNetworkReply::finished, this, [this, reply] { onReplyFinished( reply ); } );
  }
}

void OfflineMapDownloader::onReplyFinished( QNetworkReply *reply )
{
  reply->deleteLater();

  // the download was stopped in the meantime
  if ( !mReplies.remove( reply ) )
    return;

  ++mDone;

  const int status = reply->attribute( QNetworkRequest::HttpStatusCodeAttribute ).toInt();
  // error of the reply is not enough, tiles missing in the storage are reported as "not found" too when offline
  const bool isEmptyTile = status == 404 || status == 410 || ( reply->error() == QNetworkReply::NoError && reply->bytesAvailable() == 0 );

  if ( isEmptyTile )
  {
    mFailedInRow = 0; // servers do not have tiles where there is nothing to show
  }
  else if ( reply->error() != QNetworkReply::NoError )
  {
    ++mFailed;
    ++mFailedInRow;
    CoreUtils::log( QStringLiteral( "Offline maps" ), QStringLiteral( "Tile download failed: %1, HTTP status %2" ).arg( static_cast<int>( reply->error() ) ).arg( status ) );
  }
  else
  {
    mFailedInRow = 0;
    if ( QgsNetworkAccessManager::instance()->cache()->metaData( reply->request().url() ).isValid() )
      ++mStored;
    else
      ++mNotStored;
  }

  emit progressChanged();

  if ( mFailedInRow >= MAX_FAILED_IN_ROW )
  {
    stop();
    emit failed( tr( "Map download stopped, check your connection and try again" ) );
    return;
  }

  if ( mStored == 0 && ( mNotStored >= MAX_NOT_STORED || ( mNotStored > 0 && mDone == mTotal ) ) )
  {
    stop();
    emit failed( tr( "The provider of this map does not allow saving it" ) );
    return;
  }

  if ( mDone == mTotal )
  {
    const int failedCount = mFailed + mNotStored;
    CoreUtils::log( QStringLiteral( "Offline maps" ), QStringLiteral( "Download finished, %1 stored, %2 failed" ).arg( mStored ).arg( failedCount ) );
    stop();
    emit finished( failedCount );
    return;
  }

  startNextRequests();
}

void OfflineMapDownloader::cancel()
{
  if ( mRunning )
    stop();
}

void OfflineMapDownloader::stop()
{
  mQueue.clear();

  // abort() emits finished(), which is ignored for replies that are not in the list
  const QSet<QNetworkReply *> replies = mReplies;
  mReplies.clear();
  for ( QNetworkReply *reply : replies )
    reply->abort();

  mRunning = false;
  emit runningChanged();
}

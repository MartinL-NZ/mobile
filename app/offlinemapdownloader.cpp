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
#include <QMutex>
#include <QNetworkReply>
#include <QThread>
#include <QUrl>

#include <algorithm>
#include <atomic>
#include <cmath>

#include "qgsapplication.h"
#include "qgsauthmanager.h"
#include "qgscoordinatetransform.h"
#include "qgsdatasourceuri.h"
#include "qgsexception.h"
#include "qgsnetworkaccessmanager.h"
#include "qgsrasterblock.h"
#include "qgsrasterdataprovider.h"
#include "qgsrasterinterface.h"
#include "qgsrasterlayer.h"
#include "qgsrendercontext.h"
#include "qgstiles.h"
#include "qgsvectortiledataprovider.h"
#include "qgsvectortilelayer.h"

#include "coreutils.h"
#include "offlinemapcache.h"

static constexpr int SUGGESTED_TILES = 1000;
static constexpr int MAX_FAILED_IN_ROW = 20;
static constexpr int MAX_NOT_STORED = 10;
static constexpr int MAX_RATE_LIMITED = 30;
static constexpr int REQUEST_INTERVAL_MS = 67; // 900 tiles per minute, e.g. LINZ allows 1000
static constexpr int STORED_TILES_IN_BATCH = 100;
static constexpr int WMTS_TILES_IN_BLOCK = 8;
static constexpr double AVERAGE_TILE_SIZE = 30 * 1024; // used until we know better
static constexpr int MIN_MEASURED_TILES = 20;
static constexpr int MIN_TILES_TO_STOP = 100; // less detailed tiles come first and they can be larger than the rest
static constexpr double MIN_FREE_SPACE = 5 * 1024 * 1024; // on top of the reserve, for requests in progress
static constexpr int DEFAULT_RASTER_MAX_ZOOM = 18; // the same as in QGIS

// QgsWmsProvider marks its tile requests with this attribute, see TileAttribute in qgswmscapabilities.h
static constexpr QNetworkRequest::Attribute TILE_RENDERER_USAGE = static_cast<QNetworkRequest::Attribute>( QNetworkRequest::User + 5 );

// marks requests sent by the downloader
static constexpr QNetworkRequest::Attribute DOWNLOADER_REQUEST = static_cast<QNetworkRequest::Attribute>( QNetworkRequest::User + 1000 );

// requests are sent from a thread shared by all layers, not from the one that draws
static std::atomic<bool> sCapturing { false };
static QMutex sCapturedMutex;
static QList<QNetworkRequest> sCapturedRequests;
static QSet<QUrl> sCapturedUrls;

OfflineMapDownloader::OfflineMapDownloader( QObject *parent )
  : QObject( parent )
{
  mTimer.setInterval( REQUEST_INTERVAL_MS );
  connect( &mTimer, &QTimer::timeout, this, &OfflineMapDownloader::processQueue );
}

OfflineMapDownloader::~OfflineMapDownloader()
{
  if ( mPrepareThread )
  {
    mPrepareFeedback->cancel();
    mPrepareThread->wait();
    sCapturing = false;
    delete mPrepareThread;
  }
}

void OfflineMapDownloader::captureRequest( QNetworkRequest *request )
{
  if ( !request )
    return;

  // some providers require it for downloads, QGIS always overwrites the header
  if ( request->attribute( DOWNLOADER_REQUEST ).toBool() )
    request->setRawHeader( "User-Agent", QStringLiteral( "MerginMapsMobile/%1 (offline map download)" ).arg( CoreUtils::appVersion() ).toUtf8() );

  if ( !sCapturing )
    return;

  // the map is drawn with the View usage, so its requests are not affected
  if ( request->attribute( TILE_RENDERER_USAGE, -1 ).toInt() != static_cast<int>( Qgis::RendererUsage::Export ) )
    return;

  // do not take over internal attributes of the provider
  QNetworkRequest captured( request->url() );
  captured.setSslConfiguration( request->sslConfiguration() );
  const QList<QByteArray> headers = request->rawHeaderList();
  for ( const QByteArray &header : headers )
    captured.setRawHeader( header, request->rawHeader( header ) );
  captured.setAttribute( QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::PreferCache );
  captured.setAttribute( QNetworkRequest::CacheSaveControlAttribute, true );

  // the provider asks only for tiles that are not stored, so this fails immediately without using the network
  request->setAttribute( QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysCache );

  // failed requests are repeated by the provider
  const QMutexLocker locker( &sCapturedMutex );
  if ( !sCapturedUrls.contains( captured.url() ) )
  {
    sCapturedUrls.insert( captured.url() );
    sCapturedRequests << captured;
  }
}

bool OfflineMapDownloader::running() const
{
  return mRunning;
}

double OfflineMapDownloader::progress() const
{
  return mTotal > 0 ? static_cast<double>( mDone ) / mTotal : 0;
}

double OfflineMapDownloader::expectedSize() const
{
  if ( mReceivedTiles < MIN_MEASURED_TILES )
    return 0;

  return mReceivedBytes + mReceivedBytes / mReceivedTiles * ( mTotal - mDone );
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
    if ( provider && provider->supportsAsync() && !QUrl( provider->sourcePath() ).isLocalFile() )
      source.type = TileType::Vector;
    source.url = provider ? provider->sourcePath() : QString();
    source.minZoom = vectorTileLayer->sourceMinZoom();
    source.maxZoom = vectorTileLayer->sourceMaxZoom();
  }
  else if ( QgsRasterLayer *rasterLayer = qobject_cast<QgsRasterLayer *>( layer ); rasterLayer && layer->providerType() == QLatin1String( "wms" ) )
  {
    QgsDataSourceUri uri;
    uri.setEncodedUri( layer->source() );
    source.url = uri.param( QStringLiteral( "url" ) );
    const QString type = uri.param( QStringLiteral( "type" ) );
    if ( QUrl( source.url ).isLocalFile() || type == QLatin1String( "mbtiles" ) )
      return source;

    if ( type == QLatin1String( "xyz" ) )
    {
      source.type = TileType::Xyz;
      if ( uri.hasParam( QStringLiteral( "zmin" ) ) )
        source.minZoom = uri.param( QStringLiteral( "zmin" ) ).toInt();
      source.maxZoom = uri.hasParam( QStringLiteral( "zmax" ) ) ? uri.param( QStringLiteral( "zmax" ) ).toInt() : DEFAULT_RASTER_MAX_ZOOM;
    }
    else if ( uri.hasParam( QStringLiteral( "tileMatrixSet" ) ) && rasterLayer->dataProvider() )
    {
      source.resolutions = rasterLayer->dataProvider()->nativeResolutions();
      std::sort( source.resolutions.begin(), source.resolutions.end(), std::greater<double>() );
      if ( !source.resolutions.isEmpty() )
      {
        source.type = TileType::Wmts;
        source.maxZoom = static_cast<int>( source.resolutions.count() ) - 1;
      }
    }
  }

  return source;
}

bool OfflineMapDownloader::isTileLayer( QgsMapLayer *layer )
{
  return tileSource( layer ).type != TileType::Unsupported;
}

QString OfflineMapDownloader::providerHost( QgsMapLayer *layer )
{
  return OfflineMapPolicy::host( tileSource( layer ).url );
}

bool OfflineMapDownloader::needsApproval( QgsMapLayer *layer )
{
  return isTileLayer( layer ) && OfflineMapPolicy::rule( providerHost( layer ) ).permission == OfflineMapPolicy::Permission::NeedsApproval;
}

bool OfflineMapDownloader::isApproved( QgsMapLayer *layer )
{
  return OfflineMapPolicy::isApproved( providerHost( layer ) );
}

void OfflineMapDownloader::setApproved( QgsMapLayer *layer, bool approved )
{
  const QString host = providerHost( layer );
  OfflineMapPolicy::setApproved( host, approved );
  CoreUtils::log( QStringLiteral( "Offline maps" ), QStringLiteral( "User %1 permission to save maps from %2" ).arg( approved ? QStringLiteral( "confirmed" ) : QStringLiteral( "withdrew" ), host ) );
}

bool OfflineMapDownloader::checkPermissions( const QList<QNetworkRequest> &requests, const QString &layerHost )
{
  QSet<QString> hosts;
  for ( const QNetworkRequest &request : requests )
    hosts.insert( request.url().host().toLower() );

  for ( const QString &host : std::as_const( hosts ) )
  {
    OfflineMapPolicy::approveTileHost( layerHost, host );
    if ( !OfflineMapPolicy::isOfflineUseAllowed( host ) )
      return false;
  }
  return true;
}

QString OfflineMapDownloader::unavailableReason( QgsMapLayer *layer )
{
  const TileSource source = tileSource( layer );
  if ( OfflineMapPolicy::rule( OfflineMapPolicy::host( source.url ) ).permission == OfflineMapPolicy::Permission::Forbidden )
    return tr( "The provider of this map does not allow downloading it for offline use." );

  if ( source.type != TileType::Unsupported || !qobject_cast<QgsRasterLayer *>( layer ) || !layer->isValid() )
    return QString();

  const QString provider = layer->providerType();
  if ( provider == QLatin1String( "wms" ) && !QUrl( source.url ).isLocalFile() && !layer->source().contains( QLatin1String( "type=mbtiles" ) ) )
    return tr( "This map uses WMS, which can't be downloaded. If the provider also offers it as WMTS or XYZ, use that in your project instead." );

  if ( provider == QLatin1String( "arcgismapserver" ) || provider == QLatin1String( "wcs" ) )
    return tr( "This type of online map can't be downloaded. If the provider also offers it as WMTS or XYZ, use that in your project instead." );

  return QString();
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

  const bool isWmts = tileSource( layer ).type == TileType::Wmts;
  const QgsCoordinateReferenceSystem tilesCrs = isWmts ? layer->crs() : tileMatrix( layer, maximumZoom( layer ) ).crs();
  QgsCoordinateTransform transform( mapSettings->destinationCrs(), tilesCrs, mapSettings->transformContext() );
  transform.setBallparkTransformsAreAppropriate( true );
  try
  {
    const QgsRectangle extent = transform.transformBoundingBox( mapSettings->visibleExtent() );
    return isWmts ? extent.intersect( layer->extent() ) : extent;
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

static QSize wmtsTileSize( QgsMapLayer *layer )
{
  // set by QgsWmsProvider
  const QgsDataProvider *provider = layer->dataProvider();
  const QSize size( provider->property( "tileWidth" ).toInt(), provider->property( "tileHeight" ).toInt() );
  return size.isEmpty() ? QSize( 256, 256 ) : size;
}

double OfflineMapDownloader::tileCount( QgsMapLayer *layer, InputMapSettings *mapSettings, int maxZoom )
{
  const QgsRectangle extent = layerExtent( layer, mapSettings );
  if ( extent.isEmpty() )
    return 0;

  const TileSource source = tileSource( layer );
  double count = 0;
  for ( int zoom = source.minZoom; zoom <= qMin( maxZoom, source.maxZoom ); ++zoom )
  {
    if ( source.type == TileType::Wmts )
    {
      // origin of the tiles is not known, so this is the upper limit
      const QSize size = wmtsTileSize( layer );
      const double resolution = source.resolutions.at( zoom );
      count += ( std::ceil( extent.width() / resolution / size.width() ) + 1 ) * ( std::ceil( extent.height() / resolution / size.height() ) + 1 );
    }
    else
    {
      count += tilesInRange( tileMatrix( layer, zoom ).tileRangeFromExtent( extent ) );
    }
  }

  return count;
}

int OfflineMapDownloader::suggestedZoom( QgsMapLayer *layer, InputMapSettings *mapSettings )
{
  int zoom = maximumZoom( layer );
  while ( zoom > minimumZoom( layer ) && tileCount( layer, mapSettings, zoom ) > SUGGESTED_TILES )
    --zoom;

  return zoom;
}

QString OfflineMapDownloader::downloadProblem( QgsMapLayer *layer, double tileCount ) const
{
  if ( tileCount <= 0 )
    return tr( "There is nothing to download in this area" );

  const OfflineMapPolicy::Rule rule = OfflineMapPolicy::rule( providerHost( layer ) );
  if ( tileCount > rule.maxTiles )
    return tr( "The area is too large, zoom in or choose less detail" );

  const double size = estimatedSize( layer, tileCount );
  if ( size + MIN_FREE_SPACE > static_cast<double>( OfflineMapCache::availableSpace() ) )
    return tr( "There is not enough free space on your device. Free up some space, zoom in or choose less detail" );

  // a new download must not push out most of the maps stored before
  if ( size > OfflineMapCache::sizeLimit() / 2.0 || ( rule.maxBytes > 0 && size > rule.maxBytes ) )
    return tr( "The area is too large, zoom in or choose less detail" );

  return QString();
}

double OfflineMapDownloader::estimatedSize( QgsMapLayer *layer, double tileCount ) const
{
  return tileCount * ( layer ? mTileSizes.value( layer->id(), AVERAGE_TILE_SIZE ) : AVERAGE_TILE_SIZE );
}

int OfflineMapDownloader::estimatedMinutes( double tileCount )
{
  return static_cast<int>( std::ceil( tileCount * REQUEST_INTERVAL_MS / 1000 / 60 ) );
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
  // the thread can be still finishing after the previous download was cancelled
  if ( mRunning || mPrepareThread || !isTileLayer( layer ) )
    return;

  if ( !OfflineMapPolicy::isOfflineUseAllowed( providerHost( layer ) ) )
  {
    emit failed( tr( "You need a permission from the provider of this map to download it" ) );
    return;
  }

  const QString problem = downloadProblem( layer, tileCount( layer, mapSettings, maxZoom ) );
  if ( !problem.isEmpty() )
  {
    emit failed( problem );
    return;
  }

  const QgsRectangle extent = layerExtent( layer, mapSettings );
  if ( tileSource( layer ).type == TileType::Wmts )
    downloadWmts( layer, extent, maxZoom );
  else
    download( createRequests( layer, extent, maxZoom ), layer->id() );
}

void OfflineMapDownloader::downloadWmts( QgsMapLayer *layer, const QgsRectangle &extent, int maxZoom )
{
  if ( OfflineMapCache::isStoredDataOnly() )
  {
    emit failed( tr( "Maps can't be downloaded while you are offline or using saved maps only" ) );
    return;
  }

  // the clone does not know DPI of the screen, so it uses exactly the requested resolutions
  std::shared_ptr<QgsRasterDataProvider> provider( qobject_cast<QgsRasterLayer *>( layer )->dataProvider()->clone() );
  provider->setDpi( -1 );

  const QList<double> resolutions = tileSource( layer ).resolutions.mid( 0, maxZoom + 1 );
  const QSize blockSize = wmtsTileSize( layer ) * WMTS_TILES_IN_BLOCK;

  mPrepareFeedback = std::make_shared<QgsRasterBlockFeedback>();
  QgsRenderContext context;
  context.setRendererUsage( Qgis::RendererUsage::Export ); // see captureRequest()
  mPrepareFeedback->setRenderContext( context );

  {
    const QMutexLocker locker( &sCapturedMutex );
    sCapturedRequests.clear();
    sCapturedUrls.clear();
  }
  sCapturing = true;

  mTotal = 0;
  mDone = 0;
  emit progressChanged();
  setRunning( true );

  const std::shared_ptr<QgsRasterBlockFeedback> feedback = mPrepareFeedback;
  const std::shared_ptr<bool> hasStoredTiles = std::make_shared<bool>( false );

  mPrepareThread = QThread::create( [provider, feedback, hasStoredTiles, resolutions, blockSize, extent]() mutable
  {
    for ( const double resolution : resolutions )
    {
      const int width = std::max( 1, static_cast<int>( std::ceil( extent.width() / resolution ) ) );
      const int height = std::max( 1, static_cast<int>( std::ceil( extent.height() / resolution ) ) );
      for ( int y = 0; y < height; y += blockSize.height() )
      {
        for ( int x = 0; x < width; x += blockSize.width() )
        {
          if ( feedback->isCanceled() )
          {
            provider.reset();
            return;
          }

          const int blockWidth = std::min( blockSize.width(), width - x );
          const int blockHeight = std::min( blockSize.height(), height - y );
          const double xMin = extent.xMinimum() + x * resolution;
          const double yMax = extent.yMaximum() - y * resolution;
          const QgsRectangle blockExtent( xMin, yMax - blockHeight * resolution, xMin + blockWidth * resolution, yMax );
          const std::unique_ptr<QgsRasterBlock> block( provider->block( 1, blockExtent, blockWidth, blockHeight, feedback.get() ) );

          // only stored tiles are drawn
          if ( !*hasStoredTiles && block && block->isValid() )
            *hasStoredTiles = qAlpha( block->color( blockHeight / 2, blockWidth / 2 ) ) > 0;
        }
      }
    }
    provider.reset(); // it has to be deleted in the thread where it lives
  } );
  provider->moveToThread( mPrepareThread );
  provider.reset();

  const QString layerId = layer->id();
  const QString layerHost = providerHost( layer );
  connect( mPrepareThread, &QThread::finished, this, [this, feedback, hasStoredTiles, layerId, layerHost]
  {
    sCapturing = false;
    mPrepareThread->deleteLater();
    mPrepareThread = nullptr;
    mPrepareFeedback.reset();

    QList<QNetworkRequest> requests;
    {
      const QMutexLocker locker( &sCapturedMutex );
      requests.swap( sCapturedRequests );
      sCapturedUrls.clear();
    }

    if ( feedback->isCanceled() )
      return;

    setRunning( false );
    if ( !checkPermissions( requests, layerHost ) )
      emit failed( tr( "The provider of this map does not allow downloading it for offline use." ) );
    else if ( !requests.isEmpty() )
      download( requests, layerId );
    else if ( *hasStoredTiles )
      emit finished( 0 );
    else
      emit failed( tr( "There is nothing to download in this area" ) );
  } );
  mPrepareThread->start();
}

void OfflineMapDownloader::download( const QList<QNetworkRequest> &requests, const QString &layerId )
{
  if ( mRunning || requests.isEmpty() )
    return;

  if ( OfflineMapCache::isStoredDataOnly() )
  {
    emit failed( tr( "Maps can't be downloaded while you are offline or using saved maps only" ) );
    return;
  }

  if ( !checkPermissions( requests, QString() ) )
  {
    emit failed( tr( "You need a permission from the provider of this map to download it" ) );
    return;
  }

  mRule = OfflineMapPolicy::rule( requests.first().url().host().toLower() );

  CoreUtils::log( QStringLiteral( "Offline maps" ), QStringLiteral( "Downloading %1 tiles" ).arg( requests.count() ) );

  mQueue = requests;
  mLayerId = layerId;
  mReceivedBytes = 0;
  mReceivedTiles = 0;
  mTotal = static_cast<int>( requests.count() );
  mDone = 0;
  mStored = 0;
  mNotStored = 0;
  mFailed = 0;
  mFailedInRow = 0;
  mRateLimited = 0;
  mPausedUntil = QDateTime();
  setRunning( true );
  emit progressChanged();

  mTimer.start();
}

void OfflineMapDownloader::setRunning( bool running )
{
  if ( mRunning == running )
    return;

  mRunning = running;
  emit runningChanged();
}

static bool isStored( const QNetworkRequest &request )
{
  const QNetworkCacheMetaData metaData = QgsNetworkAccessManager::instance()->cache()->metaData( request.url() );
  return metaData.isValid() && metaData.expirationDate().isValid() && metaData.expirationDate() > QDateTime::currentDateTime();
}

void OfflineMapDownloader::processQueue()
{
  if ( mPausedUntil.isValid() && QDateTime::currentDateTime() < mPausedUntil )
    return;

  // tiles we already have do not count to the limit of requests
  int storedCount = 0;
  while ( storedCount < STORED_TILES_IN_BATCH && !mQueue.isEmpty() && isStored( mQueue.first() ) )
  {
    mQueue.removeFirst();
    ++storedCount;
  }

  if ( storedCount > 0 )
  {
    mDone += storedCount;
    mStored += storedCount;
    emit progressChanged();
    checkFinished();
  }

  if ( storedCount == STORED_TILES_IN_BATCH || mQueue.isEmpty() || mReplies.count() >= mRule.parallelRequests )
    return;

  if ( !checkSpace() )
    return;

  QNetworkRequest request = mQueue.takeFirst();
  request.setAttribute( DOWNLOADER_REQUEST, true );
  QNetworkReply *reply = QgsNetworkAccessManager::instance()->get( request );
  mReplies.insert( reply );
  connect( reply, &QNetworkReply::finished, this, [this, reply] { onReplyFinished( reply ); } );
}

void OfflineMapDownloader::onReplyFinished( QNetworkReply *reply )
{
  reply->deleteLater();

  // the download was stopped in the meantime
  if ( !mReplies.remove( reply ) )
    return;

  const int status = reply->attribute( QNetworkRequest::HttpStatusCodeAttribute ).toInt();
  if ( status == 429 )
  {
    if ( ++mRateLimited > MAX_RATE_LIMITED )
    {
      stop();
      emit failed( tr( "The provider of this map limits downloads, try again later to download the rest" ) );
      return;
    }

    const int seconds = reply->rawHeader( "Retry-After" ).toInt(); // 0 if missing
    mPausedUntil = QDateTime::currentDateTime().addSecs( qBound( 1, seconds > 0 ? seconds : 10, 60 ) );
    mQueue.prepend( reply->request() );
    return;
  }

  ++mDone;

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
    mReceivedBytes += static_cast<double>( reply->bytesAvailable() );
    ++mReceivedTiles;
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

  checkFinished();
}

bool OfflineMapDownloader::checkSpace()
{
  const double available = static_cast<double>( OfflineMapCache::availableSpace() );
  const double expected = mReceivedTiles >= MIN_TILES_TO_STOP ? expectedSize() : mReceivedBytes;

  if ( mRule.maxBytes > 0 && mReceivedBytes >= mRule.maxBytes )
  {
    stop();
    emit failed( tr( "Map download stopped, it reached the size the provider allows for one download. Download the rest as smaller areas" ) );
    return false;
  }

  if ( available < MIN_FREE_SPACE || expected - mReceivedBytes > available )
  {
    stop();
    emit failed( tr( "Map download stopped, there is not enough free space on your device" ) );
    return false;
  }

  if ( expected > static_cast<double>( OfflineMapCache::sizeLimit() ) )
  {
    stop();
    emit failed( tr( "Map download stopped, it is larger than the space for saved maps. Zoom in or choose less detail" ) );
    return false;
  }

  return true;
}

void OfflineMapDownloader::checkFinished()
{
  if ( mDone < mTotal )
    return;

  const int failedCount = mFailed + mNotStored;
  CoreUtils::log( QStringLiteral( "Offline maps" ), QStringLiteral( "Download finished, %1 stored, %2 failed" ).arg( mStored ).arg( failedCount ) );
  stop();
  emit finished( failedCount );
}

void OfflineMapDownloader::cancel()
{
  if ( mRunning )
    stop();
}

void OfflineMapDownloader::stop()
{
  mTimer.stop();
  mQueue.clear();

  if ( !mLayerId.isEmpty() && mReceivedTiles >= MIN_MEASURED_TILES )
    mTileSizes.insert( mLayerId, mReceivedBytes / mReceivedTiles );

  if ( mPrepareFeedback )
    mPrepareFeedback->cancel();

  // abort() emits finished(), which is ignored for replies that are not in the list
  const QSet<QNetworkReply *> replies = mReplies;
  mReplies.clear();
  for ( QNetworkReply *reply : replies )
    reply->abort();

  setRunning( false );
}

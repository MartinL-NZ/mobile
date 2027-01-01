/***************************************************************************
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 ***************************************************************************/

#include "mapattribution.h"

#include <QCryptographicHash>
#include <QRegularExpression>
#include <QSettings>
#include <QStringList>
#include <QUrl>

#include "qgsdatasourceuri.h"
#include "qgsrasterlayer.h"
#include "qgsvectortilelayer.h"

#include "inpututils.h"
#include "offlinemappolicy.h"

static const QString SETTINGS_GROUP = QStringLiteral( "inputApp/mapAttributions/" );

MapAttribution::MapAttribution( QObject *parent )
  : QObject( parent )
{
}

static QString link( const QString &url, const QString &text )
{
  return QStringLiteral( "<a href=\"%1\">%2</a>" ).arg( url, text );
}

static bool isHost( const QString &host, const QString &expected )
{
  return host == expected || host.endsWith( '.' + expected );
}

QString MapAttribution::providerText( const QString &url, const QString &layers )
{
  const QString host = OfflineMapPolicy::host( url );
  const QString copyright = QString::fromUtf8( "\u00A9 " );

  // https://www.linz.govt.nz/guidance/data-service/linz-basemaps-guide/how-use-linz-basemaps-apis
  if ( isHost( host, QStringLiteral( "basemaps.linz.govt.nz" ) ) )
  {
    const bool isTopographic = url.contains( QLatin1String( "/topographic" ) ) || layers.startsWith( QLatin1String( "topographic" ) );
    return copyright + link( QStringLiteral( "https://www.linz.govt.nz/linz-copyright" ), QStringLiteral( "LINZ CC BY 4.0" ) ) + ' ' +
           copyright + link( QStringLiteral( "https://www.linz.govt.nz/data/linz-data/linz-basemaps/data-attribution" ),
                             isTopographic ? QStringLiteral( "Basemap contributors" ) : QStringLiteral( "Imagery Basemap contributors" ) );
  }

  // https://www.linz.govt.nz/data/licensing-and-using-data/attributing-elevation-or-aerial-imagery-data
  if ( isHost( host, QStringLiteral( "data.linz.govt.nz" ) ) || isHost( host, QStringLiteral( "data-cdn.linz.govt.nz" ) ) )
    return link( QStringLiteral( "https://www.linz.govt.nz/data/licensing-and-using-data/attributing-elevation-or-aerial-imagery-data" ), QStringLiteral( "Sourced from LINZ. CC BY 4.0" ) );

  // https://openfreemap.org
  if ( isHost( host, QStringLiteral( "openfreemap.org" ) ) )
    return link( QStringLiteral( "https://openfreemap.org" ), QStringLiteral( "OpenFreeMap" ) ) + ' ' +
           link( QStringLiteral( "https://www.openmaptiles.org/" ), copyright + QStringLiteral( "OpenMapTiles" ) ) + QStringLiteral( " Data from " ) +
           link( QStringLiteral( "https://www.openstreetmap.org/copyright" ), QStringLiteral( "OpenStreetMap" ) );

  // https://osmfoundation.org/wiki/Licence/Attribution_Guidelines
  if ( isHost( host, QStringLiteral( "tile.openstreetmap.org" ) ) )
    return link( QStringLiteral( "https://www.openstreetmap.org/copyright" ), copyright + QStringLiteral( "OpenStreetMap contributors" ) );

  // https://basemap.at
  if ( isHost( host, QStringLiteral( "basemap.at" ) ) || isHost( host, QStringLiteral( "mapsneu.wien.gv.at" ) ) )
    return QStringLiteral( "Data source: " ) + link( QStringLiteral( "https://www.basemap.at" ), QStringLiteral( "www.basemap.at" ) );

  // public domain, credit is requested
  if ( isHost( host, QStringLiteral( "nationalmap.gov" ) ) )
    return link( QStringLiteral( "https://www.usgs.gov/programs/national-geospatial-program/national-map" ), QStringLiteral( "USGS The National Map" ) );

  return QString();
}

QString MapAttribution::sanitized( const QString &text )
{
  static const QRegularExpression tagRegex( QStringLiteral( "<[^>]*>" ) );
  static const QRegularExpression hrefRegex( QStringLiteral( "^<a\\s[^>]*href\\s*=\\s*[\"']?(https?://[^\"'\\s<>]+)" ), QRegularExpression::CaseInsensitiveOption );

  const auto escaped = []( QString part )
  {
    // the text can be already escaped
    part.replace( QLatin1String( "&copy;" ), QString::fromUtf8( "\u00A9" ) );
    part.replace( QLatin1String( "&amp;" ), QLatin1String( "&" ) );
    return part.toHtmlEscaped();
  };

  QString result;
  bool isLinkOpen = false;
  qsizetype position = 0;
  QRegularExpressionMatchIterator it = tagRegex.globalMatch( text );
  while ( it.hasNext() )
  {
    const QRegularExpressionMatch tag = it.next();
    result += escaped( text.mid( position, tag.capturedStart() - position ) );
    position = tag.capturedEnd();

    const QRegularExpressionMatch href = hrefRegex.match( tag.captured() );
    if ( href.hasMatch() && !isLinkOpen )
    {
      result += QStringLiteral( "<a href=\"" ) + escaped( href.captured( 1 ) ) + QStringLiteral( "\">" );
      isLinkOpen = true;
    }
    else if ( isLinkOpen && tag.captured().startsWith( QLatin1String( "</a" ), Qt::CaseInsensitive ) )
    {
      result += QLatin1String( "</a>" );
      isLinkOpen = false;
    }
  }
  result += escaped( text.mid( position ) );
  if ( isLinkOpen )
    result += QLatin1String( "</a>" );

  return result.trimmed();
}

void MapAttribution::onlineSource( QgsMapLayer *layer, QString &url, QString &layers )
{
  url.clear();
  layers.clear();

  if ( const QgsVectorTileLayer *vectorTileLayer = qobject_cast<QgsVectorTileLayer *>( layer ) )
  {
    url = vectorTileLayer->sourcePath();
  }
  else if ( qobject_cast<QgsRasterLayer *>( layer ) )
  {
    const QString provider = layer->providerType();
    if ( provider == QLatin1String( "wms" ) )
    {
      QgsDataSourceUri uri;
      uri.setEncodedUri( layer->source() );
      url = uri.param( QStringLiteral( "url" ) );
      layers = uri.params( QStringLiteral( "layers" ) ).join( ',' );
    }
    else if ( provider == QLatin1String( "arcgismapserver" ) || provider == QLatin1String( "wcs" ) )
    {
      url = QgsDataSourceUri( layer->source() ).param( QStringLiteral( "url" ) );
    }
  }

  // local files
  if ( !url.startsWith( QLatin1String( "http" ), Qt::CaseInsensitive ) )
    url.clear();
}

QString MapAttribution::settingsKey( QgsMapLayer *layer )
{
  QString url;
  QString layers;
  onlineSource( layer, url, layers );
  if ( url.isEmpty() )
    return QString();

  // API key is usually in the query, but it can be also in the path, so do not store the address itself
  const QString address = url.section( '?', 0, 0 ) + '|' + layers;
  return SETTINGS_GROUP + QString::fromLatin1( QCryptographicHash::hash( address.toUtf8(), QCryptographicHash::Sha256 ).toHex() );
}

bool MapAttribution::needsUserText( QgsMapLayer *layer )
{
  QString url;
  QString layers;
  onlineSource( layer, url, layers );
  return !url.isEmpty() && providerText( url, layers ).isEmpty() && InputUtils::layerAttribution( layer ).isEmpty();
}

QString MapAttribution::userText( QgsMapLayer *layer )
{
  const QString key = settingsKey( layer );
  return key.isEmpty() ? QString() : QSettings().value( key ).toString();
}

void MapAttribution::setUserText( QgsMapLayer *layer, const QString &text )
{
  const QString key = settingsKey( layer );
  if ( key.isEmpty() || userText( layer ) == text )
    return;

  if ( text.trimmed().isEmpty() )
    QSettings().remove( key );
  else
    QSettings().setValue( key, text );

  emit changed();
}

QString MapAttribution::layerText( QgsMapLayer *layer )
{
  if ( !layer )
    return QString();

  QString url;
  QString layers;
  onlineSource( layer, url, layers );

  const QString provider = providerText( url, layers );
  if ( !provider.isEmpty() )
    return provider;

  const QString project = sanitized( InputUtils::layerAttribution( layer ) );
  return project.isEmpty() ? sanitized( userText( layer ) ) : project;
}

QString MapAttribution::mapText( InputMapSettings *mapSettings )
{
  if ( !mapSettings )
    return QString();

  QStringList texts;
  const QList<QgsMapLayer *> layers = mapSettings->layers();
  for ( QgsMapLayer *layer : layers )
  {
    const QString text = layerText( layer );
    if ( !text.isEmpty() && !texts.contains( text ) )
      texts << text;
  }
  return texts.join( QStringLiteral( " | " ) );
}

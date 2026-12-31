/***************************************************************************
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 ***************************************************************************/

#include "offlinemappolicy.h"

#include <QMutex>
#include <QRegularExpression>
#include <QSettings>
#include <QStringList>

static const QString SETTINGS_KEY = QStringLiteral( "inputApp/offlineMapApprovals" );

namespace
{
  struct KnownProvider
  {
    const char *host; // includes subdomains
    OfflineMapPolicy::Rule rule;
  };
}

// Terms of the providers were checked in January 2027
static const KnownProvider KNOWN_PROVIDERS[] =
{
  // https://openfreemap.org/tos/ - 3000 tiles and 50 MB for one download, 4 parallel requests, unique user agent
  { "tiles.openfreemap.org", { OfflineMapPolicy::Permission::Allowed, 3000, 50.0 * 1000 * 1000, 4 } },
  // https://www.linz.govt.nz/node/5807 - CC BY 4.0, 1000 tiles per minute
  { "basemaps.linz.govt.nz", { OfflineMapPolicy::Permission::Allowed, 10000, 0, 4 } },
  // https://apps.nationalmap.gov/help/HowTo.htm - no use restrictions
  { "basemap.nationalmap.gov", { OfflineMapPolicy::Permission::Allowed, 10000, 0, 4 } },
  // https://basemap.at/en - CC BY 4.0
  { "basemap.at", { OfflineMapPolicy::Permission::Allowed, 10000, 0, 4 } },
  { "mapsneu.wien.gv.at", { OfflineMapPolicy::Permission::Allowed, 10000, 0, 4 } },

  // https://operations.osmfoundation.org/policies/tiles/
  { "openstreetmap.org", { OfflineMapPolicy::Permission::Forbidden } },
  // https://developers.google.com/maps/documentation/tile/policies
  { "google.com", { OfflineMapPolicy::Permission::Forbidden } },
  { "tile.googleapis.com", { OfflineMapPolicy::Permission::Forbidden } },
  { "maps.googleapis.com", { OfflineMapPolicy::Permission::Forbidden } },
  // https://www.esri.com/content/dam/arcgisonline/docs/tou_summary.pdf - only basemaps, not maps hosted by customers
  { "arcgisonline.com", { OfflineMapPolicy::Permission::Forbidden } },
  { "basemaps.arcgis.com", { OfflineMapPolicy::Permission::Forbidden } },
  { "ibasemaps-api.arcgis.com", { OfflineMapPolicy::Permission::Forbidden } },
  { "basemaps-api.arcgis.com", { OfflineMapPolicy::Permission::Forbidden } },
  { "basemapstyles-api.arcgis.com", { OfflineMapPolicy::Permission::Forbidden } },
  { "static-map-tiles-api.arcgis.com", { OfflineMapPolicy::Permission::Forbidden } },
  { "tiledbasemaps.arcgis.com", { OfflineMapPolicy::Permission::Forbidden } },
  // Bing Maps
  { "virtualearth.net", { OfflineMapPolicy::Permission::Forbidden } },
  { "bing.com", { OfflineMapPolicy::Permission::Forbidden } },
  // https://docs.mapbox.com/ios/maps/guides/offline/concepts/ - offline maps only in applications using their SDK
  { "mapbox.com", { OfflineMapPolicy::Permission::Forbidden } },
};

// approvals are stored as "approved host|host of tiles"
static QMutex sMutex;
static bool sLoaded = false;
static QStringList sApprovals;

static QStringList &approvals()
{
  if ( !sLoaded )
  {
    sApprovals = QSettings().value( SETTINGS_KEY ).toStringList();
    sLoaded = true;
  }
  return sApprovals;
}

QString OfflineMapPolicy::host( const QString &url )
{
  static const QRegularExpression regex( QStringLiteral( "^[a-z][a-z0-9+.-]*://(?:[^/?#@]*@)?([^/?#:]+)" ), QRegularExpression::CaseInsensitiveOption );
  QString result = regex.match( url.trimmed() ).captured( 1 ).toLower();
  while ( result.endsWith( '.' ) )
    result.chop( 1 );
  return result;
}

OfflineMapPolicy::Rule OfflineMapPolicy::rule( const QString &host )
{
  for ( const KnownProvider &provider : KNOWN_PROVIDERS )
  {
    const QString providerHost = QString::fromLatin1( provider.host );
    if ( host == providerHost || host.endsWith( '.' + providerHost ) )
      return provider.rule;
  }
  return Rule();
}

bool OfflineMapPolicy::isApproved( const QString &host )
{
  const QMutexLocker locker( &sMutex );
  const QStringList &pairs = approvals();
  for ( const QString &pair : pairs )
  {
    if ( pair.section( '|', 1 ) == host )
      return !host.isEmpty();
  }
  return false;
}

void OfflineMapPolicy::setApproved( const QString &host, bool approved )
{
  if ( host.isEmpty() || rule( host ).permission != Permission::NeedsApproval )
    return;

  const QMutexLocker locker( &sMutex );
  QStringList kept;
  const QStringList &pairs = approvals();
  for ( const QString &pair : pairs )
  {
    if ( pair.section( '|', 0, 0 ) != host )
      kept << pair;
  }
  if ( approved )
    kept << host + '|' + host;

  sApprovals = kept;
  QSettings().setValue( SETTINGS_KEY, sApprovals );
}

void OfflineMapPolicy::approveTileHost( const QString &host, const QString &tileHost )
{
  if ( host.isEmpty() || tileHost.isEmpty() || !isOfflineUseAllowed( host ) || rule( tileHost ).permission != Permission::NeedsApproval )
    return;

  const QMutexLocker locker( &sMutex );
  const QString pair = host + '|' + tileHost;
  if ( approvals().contains( pair ) )
    return;

  sApprovals << pair;
  QSettings().setValue( SETTINGS_KEY, sApprovals );
}

bool OfflineMapPolicy::isOfflineUseAllowed( const QString &host )
{
  switch ( rule( host ).permission )
  {
    case Permission::Allowed:
      return true;
    case Permission::Forbidden:
      return false;
    case Permission::NeedsApproval:
      break;
  }
  return isApproved( host );
}

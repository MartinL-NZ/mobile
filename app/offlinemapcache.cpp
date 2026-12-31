/***************************************************************************
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 ***************************************************************************/

#include "offlinemapcache.h"

#include <QAbstractNetworkCache>
#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QGuiApplication>
#include <QNetworkInformation>
#include <QNetworkRequest>
#include <QPointer>
#include <QSettings>
#include <QStorageInfo>
#include <QThreadPool>

#ifdef ANDROID
#include <QJniObject>
#endif

#include "qgsnetworkaccessmanager.h"
#include "qgssettingsentryimpl.h"
#include "qgssettingsregistrycore.h"

#include "coreutils.h"
#include "offlinemappolicy.h"

static const QString SETTINGS_KEY = QStringLiteral( "inputApp/savedMapsOnly" );
static constexpr qint64 MIN_CACHE_SIZE = 1024 * 1024; // zero would mean the default size
static constexpr qint64 MAX_CACHE_SIZE = 2LL * 1024 * 1024 * 1024;
static constexpr qint64 RESERVED_SPACE = 500LL * 1024 * 1024; // always left for projects, photos and the system
static constexpr int STATE_CHECK_INTERVAL_MS = 5000;

std::atomic<bool> OfflineMapCache::sStoredDataOnly { false };
std::atomic<bool> OfflineMapCache::sLowSpace { false };

OfflineMapCache::OfflineMapCache( QObject *parent )
  : QObject( parent )
{
  mSavedMapsOnly = QSettings().value( SETTINGS_KEY, false ).toBool();
  mStateTimer.setInterval( STATE_CHECK_INTERVAL_MS );
  connect( &mStateTimer, &QTimer::timeout, this, &OfflineMapCache::updateState );
}

void OfflineMapCache::configureStorage( const QString &cacheDir )
{
  if ( !QDir().mkpath( cacheDir ) )
  {
    CoreUtils::log( QStringLiteral( "Offline maps" ), QStringLiteral( "Could not create folder %1, using the default cache" ).arg( cacheDir ) );
    // the settings are persistent, make sure an older value is not used
    QgsSettingsRegistryCore::settingsNetworkCacheDirectory->setValue( QString() );
    QgsSettingsRegistryCore::settingsNetworkCacheSize->setValue( 0 );
    return;
  }

  const qint64 maxSize = maximumSize( QStorageInfo( cacheDir ).bytesAvailable(), directorySize( cacheDir ) );

  // each thread has its own network manager and reads these settings when it is created
  QgsSettingsRegistryCore::settingsNetworkCacheDirectory->setValue( cacheDir );
  QgsSettingsRegistryCore::settingsNetworkCacheSize->setValue( maxSize );

  CoreUtils::log( QStringLiteral( "Offline maps" ), QStringLiteral( "Storing maps to %1, limit %2" ).arg( cacheDir, CoreUtils::bytesToHumanSize( static_cast<double>( maxSize ) ) ) );
}

qint64 OfflineMapCache::maximumSize( qint64 freeBytes, qint64 storedBytes )
{
  // what is already stored counts as free, otherwise the limit would shrink as the cache grows
  const qint64 share = ( freeBytes + storedBytes ) / 4;
  const qint64 withoutReserve = storedBytes + qMax( 0LL, freeBytes - RESERVED_SPACE );
  return qBound( MIN_CACHE_SIZE, qMax( storedBytes, qMin( share, withoutReserve ) ), MAX_CACHE_SIZE );
}

qint64 OfflineMapCache::availableSpace()
{
  const QString cacheDir = QgsSettingsRegistryCore::settingsNetworkCacheDirectory->value();
  const QStorageInfo storage( cacheDir.isEmpty() ? QDir::homePath() : cacheDir );
  if ( !storage.isValid() )
    return MAX_CACHE_SIZE; // not known, do not block anything

  return qMax( 0LL, storage.bytesAvailable() - RESERVED_SPACE );
}

bool OfflineMapCache::isStoredDataOnly()
{
  return sStoredDataOnly;
}

qint64 OfflineMapCache::sizeLimit()
{
  return QgsSettingsRegistryCore::settingsNetworkCacheSize->value();
}

void OfflineMapCache::startMonitoring()
{
  if ( QNetworkInformation::loadBackendByFeatures( QNetworkInformation::Feature::Reachability ) )
  {
    connect( QNetworkInformation::instance(), &QNetworkInformation::reachabilityChanged, this, &OfflineMapCache::updateState );
  }

  // the reachability signal is not reliable on Android, see isDeviceOffline(), and there is no signal for free space
  mStateTimer.start();

  connect( qGuiApp, &QGuiApplication::applicationStateChanged, this, [this]( Qt::ApplicationState state )
  {
    if ( state == Qt::ApplicationActive )
    {
      updateState();
      mStateTimer.start();
    }
    else if ( state == Qt::ApplicationSuspended )
    {
      mStateTimer.stop();
    }
  } );

  updateState();
}

bool OfflineMapCache::isDeviceOffline()
{
#ifdef ANDROID
  // Qt only learns about the connection when it changes, so it stays Unknown when the app is started offline.
  // It also reports Disconnected when Wi-Fi is lost, but mobile data still works. Therefore we ask the system.
  const QJniObject context = QNativeInterface::QAndroidApplication::context();
  const QJniObject serviceName = QJniObject::fromString( QStringLiteral( "connectivity" ) );
  const QJniObject manager = context.callObjectMethod( "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;", serviceName.object<jstring>() );
  if ( !manager.isValid() )
    return false;

  return !manager.callObjectMethod( "getActiveNetwork", "()Landroid/net/Network;" ).isValid();
#else
  const QNetworkInformation *info = QNetworkInformation::instance();
  return info && info->reachability() == QNetworkInformation::Reachability::Disconnected;
#endif
}

void OfflineMapCache::updateSpace()
{
  const bool lowSpace = availableSpace() == 0;
  if ( sLowSpace.exchange( lowSpace ) == lowSpace )
    return;

  CoreUtils::log( QStringLiteral( "Offline maps" ), lowSpace ? QStringLiteral( "Low space, new maps are not stored" ) : QStringLiteral( "Enough space to store maps" ) );
  emit lowSpaceChanged();
}

void OfflineMapCache::updateState()
{
  updateSpace();

  const bool storedDataOnly = mSavedMapsOnly || isDeviceOffline();
  if ( sStoredDataOnly.exchange( storedDataOnly ) == storedDataOnly )
    return;

  CoreUtils::log( QStringLiteral( "Offline maps" ), storedDataOnly ? QStringLiteral( "Using saved maps only" ) : QStringLiteral( "Using online maps" ) );
  emit storedDataOnlyChanged( storedDataOnly );
}

void OfflineMapCache::preprocessRequest( QNetworkRequest *request )
{
  if ( sLowSpace )
    request->setAttribute( QNetworkRequest::CacheSaveControlAttribute, false );

  // expired maps are used only if the provider or the user allows it, otherwise QGIS uses its cache as usual
  if ( sStoredDataOnly && OfflineMapPolicy::isOfflineUseAllowed( request->url().host().toLower() ) )
    useStoredDataOnly( request, QgsNetworkAccessManager::instance()->cache() );
}

void OfflineMapCache::useStoredDataOnly( QNetworkRequest *request, QAbstractNetworkCache *cache )
{
  if ( !request || !cache )
    return;

  // map tiles and service capabilities ask for PreferCache, leave everything else as it is
  const QVariant loadControl = request->attribute( QNetworkRequest::CacheLoadControlAttribute );
  if ( !loadControl.isValid() || loadControl.toInt() != QNetworkRequest::PreferCache )
    return;

  const QNetworkCacheMetaData::RawHeaderList headers = cache->metaData( request->url() ).rawHeaders();
  for ( const QNetworkCacheMetaData::RawHeader &header : headers )
  {
    // AlwaysCache always refuses these responses, PreferCache can return them until they expire (depends on Qt version)
    if ( header.first.compare( "cache-control", Qt::CaseInsensitive ) == 0 && header.second.toLower().contains( "must-revalidate" ) )
      return;
  }

  request->setAttribute( QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysCache );
}

bool OfflineMapCache::savedMapsOnly() const
{
  return mSavedMapsOnly;
}

void OfflineMapCache::setSavedMapsOnly( bool savedMapsOnly )
{
  if ( mSavedMapsOnly == savedMapsOnly )
    return;

  mSavedMapsOnly = savedMapsOnly;
  QSettings().setValue( SETTINGS_KEY, savedMapsOnly );
  emit savedMapsOnlyChanged( mSavedMapsOnly );

  updateState();
}

bool OfflineMapCache::lowSpace() const
{
  return sLowSpace;
}

qint64 OfflineMapCache::size() const
{
  return mSize;
}

void OfflineMapCache::setSize( qint64 size )
{
  if ( mSize == size )
    return;

  mSize = size;
  emit sizeChanged();
}

void OfflineMapCache::updateSize()
{
  // there can be tens of thousands of files, do not block the UI
  const QString cacheDir = QgsSettingsRegistryCore::settingsNetworkCacheDirectory->value();
  if ( cacheDir.isEmpty() )
    return;

  const QPointer<OfflineMapCache> self( this );
  QThreadPool::globalInstance()->start( [self, cacheDir]
  {
    const qint64 size = directorySize( cacheDir );
    QMetaObject::invokeMethod( qApp, [self, size] { if ( self ) self->setSize( size ); }, Qt::QueuedConnection );
  } );
}

void OfflineMapCache::clear()
{
  const QPointer<OfflineMapCache> self( this );
  QThreadPool::globalInstance()->start( [self]
  {
    // the storage is shared by network managers of all threads and guarded by a mutex
    QgsNetworkAccessManager::instance()->cache()->clear();
    QMetaObject::invokeMethod( qApp, [self] { if ( self ) self->updateSize(); }, Qt::QueuedConnection );
  } );
}

qint64 OfflineMapCache::directorySize( const QString &path )
{
  qint64 size = 0;
  QDirIterator it( path, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories );
  while ( it.hasNext() )
  {
    it.next();
    size += it.fileInfo().size();
  }
  return size;
}

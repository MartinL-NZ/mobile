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
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QGuiApplication>
#include <QNetworkInformation>
#include <QNetworkReply>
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
static constexpr int CAPABILITIES_CHECK_DELAY_MS = 3000;
static constexpr int CAPABILITIES_EXPIRATION_S = 24 * 60 * 60; // the same as in QGIS
static constexpr int STATE_CHECK_INTERVAL_MS = 5000;

std::atomic<bool> OfflineMapCache::sStoredDataOnly { false };
std::atomic<bool> OfflineMapCache::sLowSpace { false };
std::atomic<OfflineMapCache *> OfflineMapCache::sInstance { nullptr };

// marks our own requests for capabilities
static constexpr QNetworkRequest::Attribute CAPABILITIES_REQUEST = static_cast<QNetworkRequest::Attribute>( QNetworkRequest::User + 1001 );

static bool isTileRequest( const QNetworkRequest &request )
{
  // index of a raster tile (QgsWmsProvider) or column of a vector tile (QgsVectorTileDataProvider::DATA_COLUMN)
  return request.attribute( static_cast<QNetworkRequest::Attribute>( QNetworkRequest::User + 1 ) ).isValid();
}

static bool isCapabilitiesRequest( const QNetworkRequest &request )
{
  return request.attribute( QNetworkRequest::CacheLoadControlAttribute ).toInt() == QNetworkRequest::PreferCache &&
         !isTileRequest( request ) &&
         !request.attribute( CAPABILITIES_REQUEST ).toBool() &&
         request.url().toString( QUrl::RemoveUserInfo ).contains( QLatin1String( "capabilities" ), Qt::CaseInsensitive );
}

OfflineMapCache::OfflineMapCache( QObject *parent )
  : QObject( parent )
{
  mSavedMapsOnly = QSettings().value( SETTINGS_KEY, false ).toBool();
  mStateTimer.setInterval( STATE_CHECK_INTERVAL_MS );
  connect( &mStateTimer, &QTimer::timeout, this, &OfflineMapCache::updateState );
}

OfflineMapCache::~OfflineMapCache()
{
  sInstance = nullptr;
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
  sInstance = this;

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
  const bool isCapabilities = isCapabilitiesRequest( *request );
  if ( ( !sStoredDataOnly && !isCapabilities ) || !OfflineMapPolicy::isOfflineUseAllowed( request->url().host().toLower() ) )
    return;

  OfflineMapCache *instance = sInstance;
  if ( isCapabilities && instance )
  {
    const QNetworkRequest capabilitiesRequest( *request );
    QMetaObject::invokeMethod( instance, [instance, capabilitiesRequest] { instance->storeCapabilities( capabilitiesRequest ); }, Qt::QueuedConnection );
  }

  if ( sStoredDataOnly )
    useStoredDataOnly( request, QgsNetworkAccessManager::instance()->cache() );
}

void OfflineMapCache::storeCapabilities( const QNetworkRequest &request )
{
  const QUrl url = request.url();
  if ( mPendingCapabilities.contains( url ) )
    return;
  mPendingCapabilities.insert( url );

  // give QGIS time to download and store it, most of the servers allow that
  QTimer::singleShot( CAPABILITIES_CHECK_DELAY_MS, this, [this, request, url]
  {
    const QNetworkCacheMetaData stored = QgsNetworkAccessManager::instance()->cache()->metaData( url );
    if ( stored.isValid() && stored.expirationDate() > QDateTime::currentDateTime() )
    {
      mPendingCapabilities.remove( url );
      return;
    }

    QNetworkRequest ownRequest( request );
    ownRequest.setAttribute( CAPABILITIES_REQUEST, true );
    ownRequest.setAttribute( QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork );
    ownRequest.setAttribute( QNetworkRequest::CacheSaveControlAttribute, false );
    ownRequest.setAttribute( QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy );

    QNetworkReply *reply = QgsNetworkAccessManager::instance()->get( ownRequest );
    connect( reply, &QNetworkReply::finished, this, [this, reply, url]
    {
      reply->deleteLater();
      mPendingCapabilities.remove( url );

      const QByteArray data = reply->readAll();
      if ( reply->error() != QNetworkReply::NoError || !data.contains( "Capabilities" ) )
        return; // what was stored before is kept

      QNetworkCacheMetaData metaData;
      metaData.setUrl( url );
      metaData.setSaveToDisk( true );
      metaData.setLastModified( QDateTime::currentDateTime() );
      metaData.setExpirationDate( QDateTime::currentDateTime().addSecs( CAPABILITIES_EXPIRATION_S ) );
      metaData.setRawHeaders( { qMakePair( QByteArray( "Content-Type" ), reply->rawHeader( "Content-Type" ) ) } );
      QNetworkCacheMetaData::AttributesMap attributes;
      attributes.insert( QNetworkRequest::HttpStatusCodeAttribute, 200 );
      metaData.setAttributes( attributes );

      QAbstractNetworkCache *cache = QgsNetworkAccessManager::instance()->cache();
      if ( QIODevice *device = cache->prepare( metaData ) )
      {
        device->write( data );
        cache->insert( device );
        CoreUtils::log( QStringLiteral( "Offline maps" ), QStringLiteral( "Stored capabilities of %1" ).arg( url.host() ) );
      }
    } );
  } );
}

void OfflineMapCache::useStoredDataOnly( QNetworkRequest *request, QAbstractNetworkCache *cache )
{
  if ( !request || !cache )
    return;

  // map tiles and service capabilities ask for PreferCache, leave everything else as it is
  const QVariant loadControl = request->attribute( QNetworkRequest::CacheLoadControlAttribute );
  if ( !loadControl.isValid() || loadControl.toInt() != QNetworkRequest::PreferCache )
    return;

  const QNetworkCacheMetaData metaData = cache->metaData( request->url() );
  if ( !metaData.isValid() && isCapabilitiesRequest( *request ) )
    return;

  const QNetworkCacheMetaData::RawHeaderList headers = metaData.rawHeaders();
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

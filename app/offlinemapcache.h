/***************************************************************************
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 ***************************************************************************/

#ifndef OFFLINEMAPCACHE_H
#define OFFLINEMAPCACHE_H

#include <QNetworkRequest>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QUrl>

#include <atomic>

class QAbstractNetworkCache;

/**
 * Keeps online background maps usable without a connection.
 *
 * QGIS already stores downloaded map tiles in its network disk cache. This class
 * - moves that cache out of the system cache folder, so that the OS does not delete it, and makes it bigger
 * - serves stored tiles even after they expired, when the device is offline or the user asked for saved maps only
 * - stores description (capabilities) of WMS and WMTS services even if the server does not want it to be cached,
 *   layers can not be loaded without it
 * - stops storing new tiles when the device is running out of space, stored tiles are kept
 *
 * Expired tiles are used only for maps permitted by OfflineMapPolicy.
 *
 * It does not download anything on its own, only the areas the user has already looked at are available.
 */
class OfflineMapCache : public QObject
{
    Q_OBJECT

    //! Set by the user, maps are not loaded from the internet even if there is a connection (e.g. weak signal)
    Q_PROPERTY( bool savedMapsOnly READ savedMapsOnly WRITE setSavedMapsOnly NOTIFY savedMapsOnlyChanged )

    //! Size of the stored maps in bytes, -1 when not known yet. Call updateSize() to refresh it
    Q_PROPERTY( qint64 size READ size NOTIFY sizeChanged )

    //! Whether the device has so little space left that new maps are not stored
    Q_PROPERTY( bool lowSpace READ lowSpace NOTIFY lowSpaceChanged )

  public:
    explicit OfflineMapCache( QObject *parent = nullptr );
    ~OfflineMapCache() override;

    /**
     * Sets location and size of the QGIS network cache.
     * Must be called before QgsApplication::initQgis(), which creates the first network manager.
     */
    static void configureStorage( const QString &cacheDir );

    //! Starts watching the connection, call once the application is initialized
    void startMonitoring();

    //! Makes \a request use stored data only, if needed. Thread-safe, called for every QGIS request.
    static void preprocessRequest( QNetworkRequest *request );

    /**
     * Switches \a request to use only the data stored in \a cache, regardless of its expiration.
     * Does nothing for requests that did not opt in to use the cache and for responses that
     * the server forbids to use without checking with it first. Service capabilities that are not stored are still
     * requested from the server, otherwise the layer could not be loaded at all.
     */
    static void useStoredDataOnly( QNetworkRequest *request, QAbstractNetworkCache *cache );

    //! Returns whether only stored maps are used at the moment, either offline or because the user wants it
    static bool isStoredDataOnly();

    //! Returns the current limit for the stored maps in bytes
    Q_INVOKABLE static qint64 sizeLimit();

    //! Returns how much can be still stored in bytes, without the space reserved for projects, photos and the system
    static qint64 availableSpace();

    /**
     * Returns limit for the stored maps in bytes, based on free space of the device and size of the already stored maps.
     * It is never less than what is stored, so that maps are not deleted just because the device was filled by something else.
     */
    static qint64 maximumSize( qint64 freeBytes, qint64 storedBytes );

    bool savedMapsOnly() const;
    void setSavedMapsOnly( bool savedMapsOnly );

    qint64 size() const;
    bool lowSpace() const;

    //! Calculates the size in background
    Q_INVOKABLE void updateSize();

    //! Removes all stored maps in background
    Q_INVOKABLE void clear();

  signals:
    void savedMapsOnlyChanged( bool savedMapsOnly );
    void sizeChanged();
    void lowSpaceChanged();

    //! Emitted when the maps start or stop being served only from the storage
    void storedDataOnlyChanged( bool storedDataOnly );

  private:
    static bool isDeviceOffline();
    static qint64 directorySize( const QString &path );

    void updateState();
    void updateSpace();
    void setSize( qint64 size );

    //! Stores capabilities asked for by \a request, if QGIS did not do it
    void storeCapabilities( const QNetworkRequest &request );

    // read from the network threads
    static std::atomic<bool> sStoredDataOnly;
    static std::atomic<bool> sLowSpace;
    static std::atomic<OfflineMapCache *> sInstance;

    bool mSavedMapsOnly = false;
    qint64 mSize = -1;
    QTimer mStateTimer;
    QSet<QUrl> mPendingCapabilities;
};

#endif // OFFLINEMAPCACHE_H

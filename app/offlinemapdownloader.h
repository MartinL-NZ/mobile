/***************************************************************************
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 ***************************************************************************/

#ifndef OFFLINEMAPDOWNLOADER_H
#define OFFLINEMAPDOWNLOADER_H

#include <QDateTime>
#include <QHash>
#include <QList>
#include <QNetworkRequest>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTimer>

#include <memory>

#include "inputmapsettings.h"
#include "offlinemappolicy.h"
#include "qgsmaplayer.h"
#include "qgsrectangle.h"

class QNetworkReply;
class QThread;
class QgsRasterBlockFeedback;

/**
 * Downloads map tiles of an area, so that they can be viewed offline.
 *
 * It sends the same requests as the map does when it is being drawn, so the tiles end up in the storage
 * managed by OfflineMapCache and there is no need to change data source of the layer. Tiles that
 * are already stored and did not expire are not downloaded again.
 *
 * Works for XYZ raster, WMTS and vector tile layers.
 *
 * Addresses of WMTS tiles depend on capabilities of the service, which are private to the QGIS provider. Therefore
 * we let the provider draw the area in background, but its requests are captured in captureRequest() before
 * they are sent and the tiles are then downloaded in the same way as for the other layers.
 */
class OfflineMapDownloader : public QObject
{
    Q_OBJECT

    Q_PROPERTY( bool running READ running NOTIFY runningChanged )

    //! Progress of the current download [0 - 1]
    Q_PROPERTY( double progress READ progress NOTIFY progressChanged )

    //! Expected size of the current download in bytes based on the tiles received so far, 0 if not known yet
    Q_PROPERTY( double expectedSize READ expectedSize NOTIFY progressChanged )

  public:
    explicit OfflineMapDownloader( QObject *parent = nullptr );
    ~OfflineMapDownloader() override;

    /**
     * Has to be called for all QGIS network requests before they are sent. Thread-safe.
     * Captures requests for WMTS tiles and identifies the app in requests sent by the downloader.
     */
    static void captureRequest( QNetworkRequest *request );

    bool running() const;
    double progress() const;
    double expectedSize() const;

    //! Returns whether the layer consists of online map tiles
    Q_INVOKABLE static bool isTileLayer( QgsMapLayer *layer );

    //! Returns whether the user has to confirm to have a permission before the layer can be used offline
    Q_INVOKABLE static bool needsApproval( QgsMapLayer *layer );

    //! Returns whether the user confirmed to have a permission to use the layer offline
    Q_INVOKABLE static bool isApproved( QgsMapLayer *layer );
    Q_INVOKABLE static void setApproved( QgsMapLayer *layer, bool approved );

    //! Returns host of the map provider
    Q_INVOKABLE static QString providerHost( QgsMapLayer *layer );

    //! Returns why an online map can not be downloaded, empty if it can or if the layer is not an online map
    Q_INVOKABLE static QString unavailableReason( QgsMapLayer *layer );

    Q_INVOKABLE static int minimumZoom( QgsMapLayer *layer );
    Q_INVOKABLE static int maximumZoom( QgsMapLayer *layer );

    //! Returns number of tiles in the area visible in \a mapSettings for all zoom levels up to \a maxZoom
    Q_INVOKABLE static double tileCount( QgsMapLayer *layer, InputMapSettings *mapSettings, int maxZoom );

    //! Returns the most detailed zoom level that is still a reasonably small download
    Q_INVOKABLE static int suggestedZoom( QgsMapLayer *layer, InputMapSettings *mapSettings );

    //! Returns why so many tiles can not be downloaded, empty if they can
    Q_INVOKABLE QString downloadProblem( QgsMapLayer *layer, double tileCount ) const;

    //! Returns rough size of the download in bytes, more precise if some tiles of the layer were already downloaded
    Q_INVOKABLE double estimatedSize( QgsMapLayer *layer, double tileCount ) const;

    //! Returns the shortest possible duration of the download in minutes
    Q_INVOKABLE static int estimatedMinutes( double tileCount );

    //! Downloads the area visible in \a mapSettings for all zoom levels up to \a maxZoom
    Q_INVOKABLE void downloadArea( QgsMapLayer *layer, InputMapSettings *mapSettings, int maxZoom );

    Q_INVOKABLE void cancel();

    //! Downloads and stores all \a requests, they belong to the layer \a layerId
    void download( const QList<QNetworkRequest> &requests, const QString &layerId = QString() );

    //! Returns address of an XYZ raster tile, it has to be the same as the one QGIS uses for rendering
    static QString rasterTileUrl( const QString &urlTemplate, int zoom, int column, int row );

  signals:
    void runningChanged();
    void progressChanged();

    //! Emitted when all tiles were processed, \a failedCount of them could not be downloaded
    void finished( int failedCount );

    //! Emitted when the download was stopped because of an error
    void failed( const QString &message );

  private:
    enum class TileType
    {
      Unsupported,
      Vector,
      Xyz,
      Wmts
    };

    //! Source of tiles, extracted from a layer
    struct TileSource
    {
      TileType type = TileType::Unsupported;
      QString url;
      int minZoom = 0;
      int maxZoom = 0;
      QList<double> resolutions; // only for WMTS, zoom level is an index to this list
    };

    static TileSource tileSource( QgsMapLayer *layer );
    static QgsRectangle layerExtent( QgsMapLayer *layer, InputMapSettings *mapSettings );
    static QList<QNetworkRequest> createRequests( QgsMapLayer *layer, const QgsRectangle &extent, int maxZoom );

    //! Finds out requests for WMTS tiles in background and downloads them
    void downloadWmts( QgsMapLayer *layer, const QgsRectangle &extent, int maxZoom );

    void setRunning( bool running );
    void processQueue();
    void checkFinished();

    //! Checks that all \a requests are permitted, \a layerHost is the host the user could have approved
    static bool checkPermissions( const QList<QNetworkRequest> &requests, const QString &layerHost );

    //! Stops the download if there is not enough space for the rest, returns false in that case
    bool checkSpace();
    void onReplyFinished( QNetworkReply *reply );
    void stop();

    QList<QNetworkRequest> mQueue;
    QSet<QNetworkReply *> mReplies;
    QTimer mTimer; // limits number of requests per minute
    QDateTime mPausedUntil; // the server asked us to slow down

    QThread *mPrepareThread = nullptr;
    std::shared_ptr<QgsRasterBlockFeedback> mPrepareFeedback;

    QString mLayerId;
    OfflineMapPolicy::Rule mRule; // limits of the provider for the current download
    QHash<QString, double> mTileSizes; // average size of a tile for layers
    double mReceivedBytes = 0;
    int mReceivedTiles = 0;

    int mTotal = 0;
    int mDone = 0;
    int mStored = 0;
    int mNotStored = 0;
    int mFailed = 0;
    int mFailedInRow = 0;
    int mRateLimited = 0;
    bool mRunning = false;
};

#endif // OFFLINEMAPDOWNLOADER_H

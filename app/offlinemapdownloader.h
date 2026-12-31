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

#include <QList>
#include <QNetworkRequest>
#include <QObject>
#include <QSet>
#include <QString>

#include "inputmapsettings.h"
#include "qgsmaplayer.h"
#include "qgsrectangle.h"

class QNetworkReply;

/**
 * Downloads map tiles of an area, so that they can be viewed offline.
 *
 * It sends the same requests as the map does when it is being drawn, so the tiles end up in the storage
 * managed by OfflineMapCache and there is no need to change data source of the layer. Tiles that
 * are already stored and did not expire are not downloaded again.
 *
 * Works for XYZ raster and vector tile layers.
 */
class OfflineMapDownloader : public QObject
{
    Q_OBJECT

    Q_PROPERTY( bool running READ running NOTIFY runningChanged )

    //! Progress of the current download [0 - 1]
    Q_PROPERTY( double progress READ progress NOTIFY progressChanged )

  public:
    //! Maximum number of tiles in one download, to not overload tile servers
    static constexpr int MAX_TILES = 10000;

    explicit OfflineMapDownloader( QObject *parent = nullptr );

    bool running() const;
    double progress() const;

    //! Returns whether the layer consists of online map tiles
    Q_INVOKABLE static bool isTileLayer( QgsMapLayer *layer );

    //! Returns whether the provider is known to forbid downloading of its tiles for offline use
    Q_INVOKABLE static bool isDownloadForbidden( QgsMapLayer *layer );

    Q_INVOKABLE static int minimumZoom( QgsMapLayer *layer );
    Q_INVOKABLE static int maximumZoom( QgsMapLayer *layer );

    //! Returns number of tiles in the area visible in \a mapSettings for all zoom levels up to \a maxZoom
    Q_INVOKABLE static double tileCount( QgsMapLayer *layer, InputMapSettings *mapSettings, int maxZoom );

    //! Returns the most detailed zoom level that is still a reasonably small download
    Q_INVOKABLE static int suggestedZoom( QgsMapLayer *layer, InputMapSettings *mapSettings );

    //! Returns whether so many tiles can be downloaded
    Q_INVOKABLE static bool isAllowedCount( double tileCount );

    //! Returns rough size of the download in bytes
    Q_INVOKABLE static double estimatedSize( double tileCount );

    //! Downloads the area visible in \a mapSettings for all zoom levels up to \a maxZoom
    Q_INVOKABLE void downloadArea( QgsMapLayer *layer, InputMapSettings *mapSettings, int maxZoom );

    Q_INVOKABLE void cancel();

    //! Downloads and stores all \a requests
    void download( const QList<QNetworkRequest> &requests );

    //! Returns address of an XYZ raster tile, it has to be the same as the one QGIS uses for rendering
    static QString rasterTileUrl( const QString &urlTemplate, int zoom, int column, int row );

    static bool isForbiddenUrl( const QString &url );

  signals:
    void runningChanged();
    void progressChanged();

    //! Emitted when all tiles were processed, \a failedCount of them could not be downloaded
    void finished( int failedCount );

    //! Emitted when the download was stopped because of an error
    void failed( const QString &message );

  private:
    //! Source of tiles, extracted from a layer
    struct TileSource
    {
      bool isValid = false;
      bool isRaster = false;
      QString url; // used only for raster
      int minZoom = 0;
      int maxZoom = 0;
    };

    static TileSource tileSource( QgsMapLayer *layer );
    static QgsRectangle layerExtent( QgsMapLayer *layer, InputMapSettings *mapSettings );
    static QList<QNetworkRequest> createRequests( QgsMapLayer *layer, const QgsRectangle &extent, int maxZoom );

    void startNextRequests();
    void onReplyFinished( QNetworkReply *reply );
    void stop();

    QList<QNetworkRequest> mQueue;
    QSet<QNetworkReply *> mReplies;
    int mTotal = 0;
    int mDone = 0;
    int mStored = 0;
    int mNotStored = 0;
    int mFailed = 0;
    int mFailedInRow = 0;
    bool mRunning = false;
};

#endif // OFFLINEMAPDOWNLOADER_H

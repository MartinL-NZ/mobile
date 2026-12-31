/***************************************************************************
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 ***************************************************************************/

#include "testofflinemapdownloader.h"

#include <QtTest/QtTest>
#include <QAbstractNetworkCache>
#include <QTcpServer>
#include <QTcpSocket>

#include "offlinemapdownloader.h"
#include "offlinemappolicy.h"
#include "qgsnetworkaccessmanager.h"

//! Minimal HTTP server, returns the same response to all requests
class TileServer : public QTcpServer
{
  public:
    explicit TileServer( const QByteArray &response )
    {
      connect( this, &QTcpServer::newConnection, this, [this, response]
      {
        while ( QTcpSocket *socket = nextPendingConnection() )
        {
          connect( socket, &QTcpSocket::readyRead, socket, [this, socket, response]
          {
            const QByteArray data = socket->property( "data" ).toByteArray() + socket->readAll();
            socket->setProperty( "data", data );
            if ( !data.contains( "\r\n\r\n" ) )
              return;
            ++requestCount;
            if ( response.isEmpty() )
              return; // never respond
            socket->write( requestCount == 1 && !firstResponse.isEmpty() ? firstResponse : response );
            socket->disconnectFromHost();
          } );
          connect( socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater );
        }
      } );
      listen( QHostAddress::LocalHost );
    }

    QList<QNetworkRequest> requests( int count ) const
    {
      QList<QNetworkRequest> result;
      for ( int i = 0; i < count; ++i )
      {
        QNetworkRequest request( QUrl( QStringLiteral( "http://127.0.0.1:%1/14/1/%2.pbf" ).arg( serverPort() ).arg( i ) ) );
        request.setAttribute( QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::PreferCache );
        request.setAttribute( QNetworkRequest::CacheSaveControlAttribute, true );
        result << request;
      }
      return result;
    }

    int requestCount = 0;
    QByteArray firstResponse; // if set, used for the first request
};

static QByteArray response( const QByteArray &status, const QByteArray &headers, const QByteArray &body )
{
  return "HTTP/1.1 " + status + "\r\n" + headers + "Connection: close\r\nContent-Length: " + QByteArray::number( body.size() ) + "\r\n\r\n" + body;
}

void TestOfflineMapDownloader::testRasterTileUrl()
{
  QCOMPARE( OfflineMapDownloader::rasterTileUrl( "https://a.com/{z}/{x}/{y}.png", 3, 2, 1 ), QString( "https://a.com/3/2/1.png" ) );
  QCOMPARE( OfflineMapDownloader::rasterTileUrl( "https://a.com/{z}/{x}/{-y}.png", 3, 2, 1 ), QString( "https://a.com/3/2/6.png" ) );
  // example from Bing Maps documentation
  QCOMPARE( OfflineMapDownloader::rasterTileUrl( "https://a.com/{q}.jpg", 3, 3, 5 ), QString( "https://a.com/213.jpg" ) );
}

void TestOfflineMapDownloader::initTestCase()
{
  OfflineMapPolicy::setApproved( "127.0.0.1", true );
}

void TestOfflineMapDownloader::cleanupTestCase()
{
  OfflineMapPolicy::setApproved( "127.0.0.1", false );
}

void TestOfflineMapDownloader::testPolicy_data()
{
  QTest::addColumn<QString>( "url" );
  QTest::addColumn<QString>( "host" );
  QTest::addColumn<int>( "permission" );

  const int allowed = static_cast<int>( OfflineMapPolicy::Permission::Allowed );
  const int forbidden = static_cast<int>( OfflineMapPolicy::Permission::Forbidden );
  const int needsApproval = static_cast<int>( OfflineMapPolicy::Permission::NeedsApproval );

  QTest::newRow( "LINZ" ) << "https://basemaps.linz.govt.nz/v1/tiles/aerial/WMTSCapabilities.xml?api=KEY" << "basemaps.linz.govt.nz" << allowed;
  QTest::newRow( "OpenFreeMap" ) << "https://tiles.openfreemap.org/planet/{z}/{x}/{y}.pbf" << "tiles.openfreemap.org" << allowed;
  QTest::newRow( "OSM" ) << "https://tile.openstreetmap.org/{z}/{x}/{y}.png" << "tile.openstreetmap.org" << forbidden;
  QTest::newRow( "OSM subdomain" ) << "HTTP://A.Tile.OpenStreetMap.org:80/{z}/{x}/{y}.png" << "a.tile.openstreetmap.org" << forbidden;
  QTest::newRow( "Google" ) << "https://mt1.google.com/vt/lyrs=s&x={x}&y={y}&z={z}" << "mt1.google.com" << forbidden;
  QTest::newRow( "Bing" ) << "http://ecn.t3.tiles.virtualearth.net/tiles/a{q}.jpeg?g=1" << "ecn.t3.tiles.virtualearth.net" << forbidden;
  QTest::newRow( "Esri" ) << "https://server.arcgisonline.com/ArcGIS/rest/services/World_Imagery/MapServer/tile/{z}/{y}/{x}" << "server.arcgisonline.com" << forbidden;
  QTest::newRow( "Esri customer" ) << "https://tiles.arcgis.com/tiles/abc/{z}/{y}/{x}" << "tiles.arcgis.com" << needsApproval;
  QTest::newRow( "own server" ) << "https://user:pass@tiles.example.com/{z}/{x}/{y}.png" << "tiles.example.com" << needsApproval;
  QTest::newRow( "similar name" ) << "https://notgoogle.com/{z}/{x}/{y}.png" << "notgoogle.com" << needsApproval;
  QTest::newRow( "name in path" ) << "https://tiles.example.com/basemaps.linz.govt.nz/{z}/{x}/{y}.png" << "tiles.example.com" << needsApproval;
}

void TestOfflineMapDownloader::testPolicy()
{
  QFETCH( QString, url );
  QFETCH( QString, host );
  QFETCH( int, permission );

  QCOMPARE( OfflineMapPolicy::host( url ), host );
  QCOMPARE( static_cast<int>( OfflineMapPolicy::rule( host ).permission ), permission );
  QCOMPARE( OfflineMapPolicy::isOfflineUseAllowed( host ), permission == static_cast<int>( OfflineMapPolicy::Permission::Allowed ) );
}

void TestOfflineMapDownloader::testApproval()
{
  OfflineMapPolicy::setApproved( "maps.example.com", true );
  QVERIFY( OfflineMapPolicy::isOfflineUseAllowed( "maps.example.com" ) );
  QVERIFY( !OfflineMapPolicy::isOfflineUseAllowed( "other.example.com" ) );

  // tiles on another host follow the approved one
  OfflineMapPolicy::approveTileHost( "maps.example.com", "cdn.example.com" );
  QVERIFY( OfflineMapPolicy::isOfflineUseAllowed( "cdn.example.com" ) );
  OfflineMapPolicy::approveTileHost( "unknown.example.com", "other.example.com" );
  QVERIFY( !OfflineMapPolicy::isOfflineUseAllowed( "other.example.com" ) );

  OfflineMapPolicy::setApproved( "maps.example.com", false );
  QVERIFY( !OfflineMapPolicy::isOfflineUseAllowed( "maps.example.com" ) );
  QVERIFY( !OfflineMapPolicy::isOfflineUseAllowed( "cdn.example.com" ) );

  // it is not possible to approve what the provider forbids
  OfflineMapPolicy::setApproved( "mt1.google.com", true );
  OfflineMapPolicy::approveTileHost( "basemaps.linz.govt.nz", "mt1.google.com" );
  QVERIFY( !OfflineMapPolicy::isOfflineUseAllowed( "mt1.google.com" ) );
}

void TestOfflineMapDownloader::testDownloadNeedsApproval()
{
  TileServer server( response( "200 OK", "Cache-Control: max-age=3600\r\n", "tile" ) );
  OfflineMapDownloader downloader;
  QSignalSpy failedSpy( &downloader, &OfflineMapDownloader::failed );

  OfflineMapPolicy::setApproved( "127.0.0.1", false );
  downloader.download( server.requests( 5 ) );
  OfflineMapPolicy::setApproved( "127.0.0.1", true );

  QVERIFY( !downloader.running() );
  QCOMPARE( failedSpy.count(), 1 );
  QTest::qWait( 200 );
  QCOMPARE( server.requestCount, 0 );
}

void TestOfflineMapDownloader::testDownload_data()
{
  QTest::addColumn<QByteArray>( "serverResponse" );
  QTest::addColumn<int>( "tiles" );
  QTest::addColumn<bool>( "succeeds" );
  QTest::addColumn<bool>( "stored" );

  QTest::newRow( "stored" ) << response( "200 OK", "Cache-Control: max-age=3600\r\n", "tile" ) << 50 << true << true;
  QTest::newRow( "empty area" ) << response( "404 Not Found", "", "none" ) << 50 << true << false;
  QTest::newRow( "saving not allowed" ) << response( "200 OK", "Cache-Control: no-store\r\n", "tile" ) << 50 << false << false;
  QTest::newRow( "saving not allowed, few tiles" ) << response( "200 OK", "Cache-Control: no-store\r\n", "tile" ) << 2 << false << false;
  QTest::newRow( "server error" ) << response( "500 Internal Server Error", "", "error" ) << 50 << false << false;
}

void TestOfflineMapDownloader::testDownload()
{
  QFETCH( QByteArray, serverResponse );
  QFETCH( int, tiles );
  QFETCH( bool, succeeds );
  QFETCH( bool, stored );

  TileServer server( serverResponse );
  const QList<QNetworkRequest> requests = server.requests( tiles );

  OfflineMapDownloader downloader;
  QSignalSpy finishedSpy( &downloader, &OfflineMapDownloader::finished );
  QSignalSpy failedSpy( &downloader, &OfflineMapDownloader::failed );

  downloader.download( requests );
  QVERIFY( downloader.running() );
  QTRY_VERIFY_WITH_TIMEOUT( !downloader.running(), 20000 );

  QCOMPARE( finishedSpy.count(), succeeds ? 1 : 0 );
  QCOMPARE( failedSpy.count(), succeeds ? 0 : 1 );

  QAbstractNetworkCache *cache = QgsNetworkAccessManager::instance()->cache();
  QCOMPARE( cache->metaData( requests.last().url() ).isValid(), stored );

  if ( succeeds )
  {
    QCOMPARE( finishedSpy.first().first().toInt(), 0 );
    QCOMPARE( downloader.progress(), 1.0 );
    QCOMPARE( server.requestCount, tiles );
  }

  if ( stored )
  {
    // nothing is downloaded for the second time
    downloader.download( requests );
    QTRY_COMPARE_WITH_TIMEOUT( finishedSpy.count(), 2, 20000 );
    QCOMPARE( server.requestCount, tiles );
  }
}

void TestOfflineMapDownloader::testRateLimit()
{
  TileServer server( response( "200 OK", "Cache-Control: max-age=3600\r\n", "tile" ) );
  server.firstResponse = response( "429 Too Many Requests", "Retry-After: 1\r\n", "slow down" );
  const QList<QNetworkRequest> requests = server.requests( 5 );

  OfflineMapDownloader downloader;
  QSignalSpy finishedSpy( &downloader, &OfflineMapDownloader::finished );
  downloader.download( requests );
  QTRY_COMPARE_WITH_TIMEOUT( finishedSpy.count(), 1, 10000 );

  // the refused tile was requested again
  QCOMPARE( finishedSpy.first().first().toInt(), 0 );
  QCOMPARE( server.requestCount, 6 );
}

void TestOfflineMapDownloader::testCancel()
{
  TileServer server( QByteArray{} );
  OfflineMapDownloader downloader;
  QSignalSpy finishedSpy( &downloader, &OfflineMapDownloader::finished );
  QSignalSpy failedSpy( &downloader, &OfflineMapDownloader::failed );

  downloader.download( server.requests( 50 ) );
  QTRY_VERIFY( server.requestCount > 0 );
  downloader.cancel();

  QVERIFY( !downloader.running() );
  QTest::qWait( 100 );
  QCOMPARE( finishedSpy.count(), 0 );
  QCOMPARE( failedSpy.count(), 0 );
  QVERIFY( server.requestCount <= 4 );
}

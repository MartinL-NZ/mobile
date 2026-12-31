/***************************************************************************
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 ***************************************************************************/

#include "testofflinemapcache.h"

#include <QtTest/QtTest>
#include <QNetworkAccessManager>
#include <QNetworkDiskCache>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QTemporaryDir>

#include "offlinemapcache.h"

// nothing listens here, so whatever is returned comes from the cache
static const QUrl TILE_URL( QStringLiteral( "http://127.0.0.1:1/14/1/2.pbf" ) );

void TestOfflineMapCache::testMaximumSize()
{
  const qint64 mb = 1024 * 1024;
  QCOMPARE( OfflineMapCache::maximumSize( 0, 0 ), mb );
  QCOMPARE( OfflineMapCache::maximumSize( 4000 * mb, 0 ), 1000 * mb );
  QCOMPARE( OfflineMapCache::maximumSize( 3000 * mb, 1000 * mb ), 1000 * mb );
  QCOMPARE( OfflineMapCache::maximumSize( 100000 * mb, 0 ), 2048 * mb );

  // some space is always left for other data
  QCOMPARE( OfflineMapCache::maximumSize( 600 * mb, 0 ), 100 * mb );
  QCOMPARE( OfflineMapCache::maximumSize( 300 * mb, 0 ), mb );

  // stored maps are not deleted when there is no space left
  QCOMPARE( OfflineMapCache::maximumSize( 50 * mb, 800 * mb ), 800 * mb );
}

void TestOfflineMapCache::testUseStoredDataOnly_data()
{
  QTest::addColumn<bool>( "stored" );
  QTest::addColumn<bool>( "expired" );
  QTest::addColumn<QByteArray>( "cacheControl" );
  QTest::addColumn<bool>( "storedDataOnly" );
  QTest::addColumn<bool>( "available" );

  QTest::newRow( "fresh, online mode" ) << true << false << QByteArray( "max-age=3600" ) << false << true;
  QTest::newRow( "expired, online mode" ) << true << true << QByteArray( "max-age=1" ) << false << false;
  QTest::newRow( "fresh" ) << true << false << QByteArray( "max-age=3600" ) << true << true;
  QTest::newRow( "expired" ) << true << true << QByteArray( "max-age=1" ) << true << true;
  QTest::newRow( "no cache header" ) << true << true << QByteArray() << true << true;
  QTest::newRow( "expired, must-revalidate" ) << true << true << QByteArray( "max-age=1, must-revalidate" ) << true << false;
  QTest::newRow( "not stored" ) << false << false << QByteArray() << true << false;
}

void TestOfflineMapCache::testUseStoredDataOnly()
{
  QFETCH( bool, stored );
  QFETCH( bool, expired );
  QFETCH( QByteArray, cacheControl );
  QFETCH( bool, storedDataOnly );
  QFETCH( bool, available );

  QTemporaryDir dir;
  QNetworkAccessManager manager;
  manager.setProxy( QNetworkProxy::NoProxy );
  QNetworkDiskCache *cache = new QNetworkDiskCache( &manager );
  cache->setCacheDirectory( dir.path() );
  manager.setCache( cache );

  if ( stored )
  {
    QNetworkCacheMetaData metaData;
    metaData.setUrl( TILE_URL );
    metaData.setSaveToDisk( true );
    metaData.setExpirationDate( QDateTime::currentDateTime().addSecs( expired ? -60 : 3600 ) );
    QNetworkCacheMetaData::RawHeaderList headers;
    if ( !cacheControl.isEmpty() )
      headers << qMakePair( QByteArray( "Cache-Control" ), cacheControl );
    metaData.setRawHeaders( headers );
    QNetworkCacheMetaData::AttributesMap attributes;
    attributes.insert( QNetworkRequest::HttpStatusCodeAttribute, 200 );
    metaData.setAttributes( attributes );

    QIODevice *device = cache->prepare( metaData );
    QVERIFY( device );
    device->write( "tile" );
    cache->insert( device );
  }

  QNetworkRequest request( TILE_URL );
  request.setAttribute( QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::PreferCache );
  if ( storedDataOnly )
    OfflineMapCache::useStoredDataOnly( &request, cache );

  QScopedPointer<QNetworkReply> reply( manager.get( request ) );
  QTRY_VERIFY( reply->isFinished() );
  QCOMPARE( reply->error() == QNetworkReply::NoError, available );
  QCOMPARE( reply->readAll(), available ? QByteArray( "tile" ) : QByteArray() );
}

void TestOfflineMapCache::testRequestsWithoutCache()
{
  QTemporaryDir dir;
  QNetworkDiskCache cache;
  cache.setCacheDirectory( dir.path() );

  // did not ask for the cache
  QNetworkRequest request( TILE_URL );
  OfflineMapCache::useStoredDataOnly( &request, &cache );
  QVERIFY( !request.attribute( QNetworkRequest::CacheLoadControlAttribute ).isValid() );

  // forced refresh
  request.setAttribute( QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork );
  OfflineMapCache::useStoredDataOnly( &request, &cache );
  QCOMPARE( request.attribute( QNetworkRequest::CacheLoadControlAttribute ).toInt(), static_cast<int>( QNetworkRequest::AlwaysNetwork ) );
}

void TestOfflineMapCache::testMissingCapabilities()
{
  QTemporaryDir dir;
  QNetworkDiskCache cache;
  cache.setCacheDirectory( dir.path() );

  // nothing is stored, layer could not be loaded without asking the server
  QNetworkRequest request( QUrl( QStringLiteral( "http://127.0.0.1:1/WMTSCapabilities.xml?api=KEY" ) ) );
  request.setAttribute( QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::PreferCache );
  OfflineMapCache::useStoredDataOnly( &request, &cache );
  QCOMPARE( request.attribute( QNetworkRequest::CacheLoadControlAttribute ).toInt(), static_cast<int>( QNetworkRequest::PreferCache ) );
}

/***************************************************************************
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 ***************************************************************************/

#include "testmapattribution.h"

#include <QtTest/QtTest>
#include <QSettings>

#include "inputmapsettings.h"
#include "mapattribution.h"
#include "qgsrasterlayer.h"

static const QString LINZ_SOURCE = QStringLiteral( "type=xyz&zmin=0&zmax=22&url=https://basemaps.linz.govt.nz/v1/tiles/aerial/3857/%7Bz%7D/%7Bx%7D/%7By%7D.jpeg?api%3DKEY" );
static const QString OTHER_SOURCE = QStringLiteral( "type=xyz&zmin=0&zmax=18&url=https://tiles.example.com/%7Bz%7D/%7Bx%7D/%7By%7D.png?api%3DSECRET" );

void TestMapAttribution::testLinz()
{
  const QString aerial = MapAttribution::providerText( "https://basemaps.linz.govt.nz/v1/tiles/aerial/WMTSCapabilities.xml?api=KEY", "aerial" );
  QCOMPARE( aerial, QString::fromUtf8( "\u00A9 <a href=\"https://www.linz.govt.nz/linz-copyright\">LINZ CC BY 4.0</a> "
                                       "\u00A9 <a href=\"https://www.linz.govt.nz/data/linz-data/linz-basemaps/data-attribution\">Imagery Basemap contributors</a>" ) );

  const QString topographic = MapAttribution::providerText( "https://basemaps.linz.govt.nz/v1/tiles/topographic/3857/{z}/{x}/{y}.pbf?api=KEY" );
  QVERIFY( topographic.contains( ">Basemap contributors<" ) );

  QVERIFY( MapAttribution::providerText( "https://tiles-a.data-cdn.linz.govt.nz/services;key=KEY/tiles/v4/layer=1/EPSG:3857/{z}/{x}/{y}.png" ).contains( "Sourced from LINZ" ) );
  QVERIFY( MapAttribution::providerText( "https://tiles.example.com/basemaps.linz.govt.nz/{z}/{x}/{y}.png" ).isEmpty() );
}

void TestMapAttribution::testSanitized_data()
{
  QTest::addColumn<QString>( "text" );
  QTest::addColumn<QString>( "expected" );

  QTest::newRow( "plain" ) << QString::fromUtf8( "\u00A9 Someone & Co" ) << QString::fromUtf8( "\u00A9 Someone &amp; Co" );
  QTest::newRow( "escaped" ) << "&copy; A &amp; B" << QString::fromUtf8( "\u00A9 A &amp; B" );
  QTest::newRow( "link" ) << "<a class='x' href='https://example.com/?a=1&b=2'>Example</a>" << "<a href=\"https://example.com/?a=1&amp;b=2\">Example</a>";
  QTest::newRow( "other links" ) << "<a href=\"javascript:alert(1)\">A</a> <a href=\"file:///etc\">B</a>" << "A B";
  QTest::newRow( "other tags" ) << "<b>A</b><img src=\"https://example.com/x.png\">" << "A";
  QTest::newRow( "not closed" ) << "<a href=\"https://example.com\">A" << "<a href=\"https://example.com\">A</a>";
  QTest::newRow( "comparison" ) << "1 < 2" << "1 &lt; 2";
}

void TestMapAttribution::testSanitized()
{
  QFETCH( QString, text );
  QFETCH( QString, expected );
  QCOMPARE( MapAttribution::sanitized( text ), expected );
}

void TestMapAttribution::testLayer()
{
  MapAttribution attribution;
  QSignalSpy changedSpy( &attribution, &MapAttribution::changed );

  QgsRasterLayer linz( LINZ_SOURCE, "LINZ", "wms" );
  QVERIFY( MapAttribution::layerText( &linz ).contains( "LINZ CC BY 4.0" ) );
  QVERIFY( !MapAttribution::needsUserText( &linz ) );

  QgsRasterLayer other( OTHER_SOURCE, "Other", "wms" );
  QVERIFY( other.isValid() );
  attribution.setUserText( &other, QString() );
  changedSpy.clear();
  QVERIFY( MapAttribution::needsUserText( &other ) );
  QVERIFY( MapAttribution::layerText( &other ).isEmpty() );

  attribution.setUserText( &other, "My provider" );
  QCOMPARE( changedSpy.count(), 1 );
  QCOMPARE( MapAttribution::layerText( &other ), QString( "My provider" ) );

  // the secret key is not stored
  const QStringList keys = QSettings().allKeys();
  for ( const QString &key : keys )
    QVERIFY( !key.contains( "SECRET" ) );

  // it stays when the API key changes
  QgsRasterLayer newKey( QString( OTHER_SOURCE ).replace( "SECRET", "NEW" ), "Other", "wms" );
  QCOMPARE( MapAttribution::layerText( &newKey ), QString( "My provider" ) );

  // text from the project is preferred
  QgsLayerMetadata metadata;
  metadata.setRights( { "From project" } );
  other.setMetadata( metadata );
  QCOMPARE( MapAttribution::layerText( &other ), QString( "From project" ) );
  QVERIFY( !MapAttribution::needsUserText( &other ) );

  // text required by the provider can not be replaced
  linz.setMetadata( metadata );
  QVERIFY( MapAttribution::layerText( &linz ).contains( "LINZ CC BY 4.0" ) );

  attribution.setUserText( &newKey, QString() );
  QVERIFY( MapAttribution::layerText( &newKey ).isEmpty() );
}

void TestMapAttribution::testMap()
{
  QgsRasterLayer linz( LINZ_SOURCE, "LINZ", "wms" );
  QgsRasterLayer linzAgain( LINZ_SOURCE, "LINZ 2", "wms" );
  QgsRasterLayer other( OTHER_SOURCE, "Other", "wms" );
  QgsLayerMetadata metadata;
  metadata.setRights( { "From project" } );
  other.setMetadata( metadata );

  InputMapSettings mapSettings;
  QVERIFY( MapAttribution::mapText( &mapSettings ).isEmpty() );

  mapSettings.setLayers( { &other, &linz, &linzAgain } );
  const QString text = MapAttribution::mapText( &mapSettings );
  QVERIFY( text.startsWith( "From project | " ) );
  QCOMPARE( text.count( "LINZ CC BY 4.0" ), 1 );
}

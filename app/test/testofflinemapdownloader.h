/***************************************************************************
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 ***************************************************************************/

#ifndef TESTOFFLINEMAPDOWNLOADER_H
#define TESTOFFLINEMAPDOWNLOADER_H

#include <QObject>

class TestOfflineMapDownloader : public QObject
{
    Q_OBJECT

  private slots:
    void testRasterTileUrl();
    void initTestCase();
    void cleanupTestCase();
    void testPolicy_data();
    void testPolicy();
    void testApproval();
    void testDownloadNeedsApproval();
    void testDownload_data();
    void testDownload();
    void testRateLimit();
    void testCancel();
};

#endif // TESTOFFLINEMAPDOWNLOADER_H

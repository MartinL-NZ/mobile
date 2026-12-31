/***************************************************************************
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 ***************************************************************************/

#ifndef TESTOFFLINEMAPCACHE_H
#define TESTOFFLINEMAPCACHE_H

#include <QObject>

class TestOfflineMapCache : public QObject
{
    Q_OBJECT

  private slots:
    void testMaximumSize();
    void testUseStoredDataOnly_data();
    void testUseStoredDataOnly();
    void testRequestsWithoutCache();
    void testMissingCapabilities();
};

#endif // TESTOFFLINEMAPCACHE_H

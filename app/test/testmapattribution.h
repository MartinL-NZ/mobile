/***************************************************************************
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 ***************************************************************************/

#ifndef TESTMAPATTRIBUTION_H
#define TESTMAPATTRIBUTION_H

#include <QObject>

class TestMapAttribution : public QObject
{
    Q_OBJECT

  private slots:
    void testLinz();
    void testSanitized_data();
    void testSanitized();
    void testLayer();
    void testMap();
};

#endif // TESTMAPATTRIBUTION_H

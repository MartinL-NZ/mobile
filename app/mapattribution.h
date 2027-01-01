/***************************************************************************
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 ***************************************************************************/

#ifndef MAPATTRIBUTION_H
#define MAPATTRIBUTION_H

#include <QObject>
#include <QString>

#include "inputmapsettings.h"
#include "qgsmaplayer.h"

/**
 * Provides credits of map providers, most of the licences require to show them on the map.
 *
 * Attribution of a layer is taken from the first of these that is available:
 * - text required by the provider, if we know it
 * - rights in metadata of the layer, set by the author of the project in QGIS
 * - text entered by the user in the app, stored only on this device
 *
 * All texts are returned as simple HTML, which contains only links to web pages.
 */
class MapAttribution : public QObject
{
    Q_OBJECT

  public:
    explicit MapAttribution( QObject *parent = nullptr );

    //! Returns attribution of the layer, empty if there is none
    Q_INVOKABLE static QString layerText( QgsMapLayer *layer );

    //! Returns attributions of all layers visible on the map, without duplicates
    Q_INVOKABLE static QString mapText( InputMapSettings *mapSettings );

    //! Returns whether the layer is an online map without attribution from the provider or from the project
    Q_INVOKABLE static bool needsUserText( QgsMapLayer *layer );

    //! Returns attribution entered by the user as it was entered
    Q_INVOKABLE static QString userText( QgsMapLayer *layer );
    Q_INVOKABLE void setUserText( QgsMapLayer *layer, const QString &text );

    //! Returns attribution required by the provider of the map at \a url, empty if not known
    static QString providerText( const QString &url, const QString &layers = QString() );

    //! Removes everything except for texts and links to web pages from \a text
    static QString sanitized( const QString &text );

  signals:
    //! Emitted when the user changed a text
    void changed();

  private:
    //! Address and sublayers of an online map, empty for other layers
    static void onlineSource( QgsMapLayer *layer, QString &url, QString &layers );

    //! Returns settings key for text entered by the user, without API keys that are often part of the address
    static QString settingsKey( QgsMapLayer *layer );
};

#endif // MAPATTRIBUTION_H

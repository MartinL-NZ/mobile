/***************************************************************************
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 ***************************************************************************/

import QtQuick

import "../components"

MMDrawerDialog {
  id: root

  required property var mapLayer

  imageSource: __style.positiveMMSymbolImage
  title: qsTr( "Download this area" )
  description: qsTr( "The area you see on the map will be saved for offline use. Only download maps if the terms of their provider allow it." )

  primaryButton.text: qsTr( "Download" )
  primaryButton.enabled: internal.problem === ""
  secondaryButton.text: qsTr( "Cancel" )

  onAboutToShow: {
    internal.minZoom = __offlineMapDownloader.minimumZoom( root.mapLayer )
    internal.maxZoom = __offlineMapDownloader.maximumZoom( root.mapLayer )
    internal.zoom = __offlineMapDownloader.suggestedZoom( root.mapLayer, __activeProject.mapSettings )
    internal.update()
    __offlineMapCache.updateSize()
  }

  onPrimaryButtonClicked: {
    close()
    __offlineMapDownloader.downloadArea( root.mapLayer, __activeProject.mapSettings, internal.zoom )
  }

  onSecondaryButtonClicked: close()

  additionalContent: Column {
    width: parent.width
    spacing: __style.margin12

    Row {
      anchors.horizontalCenter: parent.horizontalCenter
      spacing: __style.margin20

      MMRoundButton {
        iconSource: __style.minusIcon
        bgndColor: __style.lightGreenColor
        enabled: internal.zoom > internal.minZoom

        onClicked: internal.changeZoom( -1 )
      }

      MMText {
        anchors.verticalCenter: parent.verticalCenter
        text: qsTr( "Detail level %1 of %2" ).arg( internal.zoom ).arg( internal.maxZoom )
        font: __style.t3
        color: __style.nightColor
      }

      MMRoundButton {
        iconSource: __style.plusIcon
        bgndColor: __style.lightGreenColor
        enabled: internal.zoom < internal.maxZoom

        onClicked: internal.changeZoom( 1 )
      }
    }

    MMText {
      width: parent.width
      horizontalAlignment: Text.AlignHCenter
      wrapMode: Text.WordWrap
      font: __style.p5
      color: internal.problem === "" ? __style.nightColor : __style.grapeColor
      text: internal.problem === ""
            ? qsTr( "%1 map tiles, roughly %2 and at least %3 min" )
              .arg( internal.tileCount )
              .arg( __inputUtils.bytesToHumanSize( internal.size ) )
              .arg( __offlineMapDownloader.estimatedMinutes( internal.tileCount ) )
            : internal.problem
    }

    MMText {
      width: parent.width
      horizontalAlignment: Text.AlignHCenter
      wrapMode: Text.WordWrap
      font: __style.p5
      color: __style.grapeColor
      visible: internal.problem === "" && __offlineMapCache.size + internal.size > __offlineMapCache.sizeLimit()
      text: qsTr( "The space for saved maps is almost full. The oldest saved maps may be deleted, including areas you downloaded." )
    }
  }

  QtObject {
    id: internal

    property int minZoom: 0
    property int maxZoom: 0
    property int zoom: 0
    property real tileCount: 0
    property real size: 0
    property string problem: ""

    function changeZoom( step ) {
      zoom += step
      update()
    }

    function update() {
      tileCount = __offlineMapDownloader.tileCount( root.mapLayer, __activeProject.mapSettings, zoom )
      size = __offlineMapDownloader.estimatedSize( root.mapLayer, tileCount )
      problem = __offlineMapDownloader.downloadProblem( root.mapLayer, tileCount )
    }
  }
}

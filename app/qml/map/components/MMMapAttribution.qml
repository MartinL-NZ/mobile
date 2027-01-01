/***************************************************************************
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 ***************************************************************************/

import QtQuick

/*
 * Credits of map providers, licences require to keep them visible on the map.
 */

Rectangle {
  id: root

  property alias text: attributionText.text
  property real maximumWidth: parent.width

  visible: text !== ""

  width: Math.min( attributionText.implicitWidth + 2 * __style.margin8, maximumWidth )
  height: attributionText.height + __style.margin4

  color: Qt.alpha( __style.polarColor, 0.8 )

  Text {
    id: attributionText

    anchors.verticalCenter: parent.verticalCenter
    x: __style.margin8
    width: root.width - 2 * __style.margin8

    font: __style.p7
    color: __style.nightColor
    linkColor: __style.forestColor
    textFormat: Text.StyledText
    wrapMode: Text.WordWrap

    onLinkActivated: function ( link ) {
      Qt.openUrlExternally( link )
    }
  }
}

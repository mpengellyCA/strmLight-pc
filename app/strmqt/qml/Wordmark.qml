import QtQuick 2.9

import StrmQt 1.0

// StrmQt fork: "Strm" in cream, "Light" in amber, beside StrmQt's aperture
// symbol, as StrmQt sets "Strm" and "Qt".
Row {
    spacing: 14
    property int size: 34

    Image {
        source: "qrc:/strmqt/res/symbol.svg"
        sourceSize.width: size * 1.4
        sourceSize.height: size * 1.4
        anchors.verticalCenter: parent.verticalCenter
    }

    Text {
        anchors.verticalCenter: parent.verticalCenter
        textFormat: Text.StyledText
        text: "Strm<font color=\"" + Brand.amber + "\">Light</font>"
        color: Brand.text
        font.family: Brand.display
        font.weight: Font.DemiBold
        font.pointSize: size
    }
}

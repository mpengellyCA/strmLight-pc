pragma Singleton
import QtQuick 2.9

// StrmQt fork: StrmQt's "Projection Booth" palette and type. Amber is for
// focus, the primary action and what is done, never decoration.
QtObject {
    readonly property color ground: "#0C0B0A"
    readonly property color surface: "#141210"
    readonly property color surfaceRaised: "#1D1A17"
    readonly property color surfaceHigh: "#262220"
    readonly property color hairline: "#2E2A26"
    readonly property color text: "#F5F1EA"
    readonly property color textMuted: "#A29A8E"
    readonly property color textFaint: "#928A80"
    readonly property color textDisabled: "#4A453F"
    readonly property color amber: "#F0A02A"
    readonly property color amberMuted: "#7A5416"
    readonly property color amberInk: "#0C0B0A"

    readonly property string display: "Archivo"
    readonly property string body: "Public Sans"
    readonly property string mono: "IBM Plex Mono"

    readonly property int radiusSmall: 4
    readonly property int radius: 8
    readonly property int radiusLarge: 12
}

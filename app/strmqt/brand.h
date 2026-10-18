#pragma once

class QGuiApplication;

// StrmQt fork: StrmQt's "Projection Booth" look (docs/BRANDING.md in the
// StrmQt source). The colours are repeated in qml/Brand.qml for QML.
namespace Brand {

// Registers the bundled fonts (Archivo, Public Sans, IBM Plex Mono) and
// makes Public Sans the application font.
void loadFonts(QGuiApplication& app);

// Sets the Material style's colours to StrmQt's palette: ground, surfaces,
// cream text and the amber accent. Called before the QML engine starts.
void applyMaterialTheme();

// Registers the Brand QML singleton (import StrmQt 1.0).
void registerQml();

}

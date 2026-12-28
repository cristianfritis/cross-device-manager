#include <gtest/gtest.h>

#include <QApplication>

// Offscreen + Fusion everywhere (CI containers and interactive host runs alike):
// these tests exercise models/widgets and row geometry deterministically without
// inheriting desktop theme padding or requiring a compositor. Both env vars must
// be set before QApplication is constructed.
int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("QT_STYLE_OVERRIDE", "Fusion");
    QApplication app(argc, argv);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}

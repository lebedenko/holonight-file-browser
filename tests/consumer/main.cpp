#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QTemporaryDir>
#include <QTimer>

#include <HolonightFileBrowser/directory_proxy_model.h>
#include <HolonightFileBrowser/directory_reader.h>
#ifdef QUICK_CONSUMER
#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>

#include <HolonightFileBrowser/quick.h>
#include <HolonightFileBrowser/selection_session.h>
#include <fcntl.h>
#include <unistd.h>
#endif
#include <iostream>
#include <memory>

#ifdef QUICK_CONSUMER
namespace {
bool hasSelectedForeground(QObject* row) {
  for (const auto* name : {"sizeColumnField", "modifiedColumnField", "lineNumberGutterField", "fallbackFileIcon"}) {
    auto* item = row->findChild<QObject*>(name);
    if (item == nullptr || item->property(item->objectName() == "fallbackFileIcon" ? "resolvedColor" : "color") !=
                               row->property("contentForeground")) {
      std::cerr << "Incorrect selected foreground for " << name;
      return false;
    }
  }
  return true;
}
int checkNativeSelection(QQuickItem* view, HolonightFileBrowser::DirectoryReader& reader, DirectoryProxyModel& sorted,
                         QEventLoop& loop) {
  QTemporaryDir collisions;
  for (const auto byte : {static_cast<char>(0xfe), static_cast<char>(0xff)}) {
    const auto path = QFile::encodeName(collisions.filePath("file")) + byte;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
    const int descriptor = ::open(path.constData(), O_CREAT | O_EXCL | O_WRONLY, 0600);
    if (descriptor < 0) {
      return 14;
    }
    ::close(descriptor);
  }
  QTimer::singleShot(5000, &loop, &QEventLoop::quit);
  reader.load(collisions.path());
  loop.exec();
  QCoreApplication::processEvents();
  if (reader.scanning() || sorted.rowCount() != 2) {
    return 15;
  }
  const auto first = sorted.index(0, 0);
  const auto second = sorted.index(1, 0);
  const auto display = first.data(DirectoryRoles::PathRole).toString();
  if (display != second.data(DirectoryRoles::PathRole).toString()) {
    return 16;
  }
  HolonightFileBrowser::SelectionSession session;
  session.setVisibleEntries({
      first.data(DirectoryRoles::NativePathRole).toByteArray(),
      second.data(DirectoryRoles::NativePathRole).toByteArray(),
  });
  view->setProperty("selectedPaths", QStringList{display});
  if (!view->setProperty("selectionSession", QVariant::fromValue(&session))) {
    return 17;
  }
  const auto selected = [view](int index) {
    view->setProperty("currentIndex", index);
    auto* item = view->property("currentItem").value<QObject*>();
    return item && item->property("selected").toBool();
  };
  session.pointer(0);
  if (!selected(0) || selected(1)) {
    return 18;
  }
  session.pointer(1);
  if (!selected(1) || selected(0)) {
    return 19;
  }
  view->setProperty("selectionSession", QVariant::fromValue<HolonightFileBrowser::SelectionSession*>(nullptr));
  if (!selected(0) || !selected(1)) {
    return 20;
  }
  return 0;
}
}  // namespace
#endif

int main(int argc, char** argv) {
#ifdef QUICK_CONSUMER
  QGuiApplication app(argc, argv);
#else
  QCoreApplication app(argc, argv);
#endif
  QTemporaryDir dir;
  if (!dir.isValid()) {
    return 1;
  }
  QFile file(dir.filePath("selected.txt"));
  if (!file.open(QIODevice::WriteOnly)) {
    return 2;
  }
  file.close();
  HolonightFileBrowser::DirectoryReader reader;
  DirectoryProxyModel sorted;
  sorted.setSourceModel(&reader);
  QEventLoop loop;
  QObject::connect(&reader, &HolonightFileBrowser::DirectoryReader::changed, &loop, [&] {
    if (!reader.scanning()) {
      loop.quit();
    }
  });
  // A deterministic test deadline, never an application user-interaction timeout.
  QTimer::singleShot(5000, &loop, &QEventLoop::quit);
  reader.load(dir.path());
  loop.exec();
  if (reader.scanning() || !reader.directoryError().isEmpty() || sorted.rowCount() != 1) {
    return 3;
  }
#ifdef QUICK_CONSUMER
  QQmlEngine engine;
#ifndef PLUGIN_ONLY
  HolonightFileBrowser::initializeEngine(engine);
#endif
  QQmlComponent component(&engine);
  component.setData(R"(
import QtQuick
import Holonight.FileBrowser
DirectoryListing {
  width: 320; height: 200
  model: DirectorySortModel { sourceModel: DirectoryReader {} }
  iconProvider: ""
  selectedPaths: ["/explicit"]
  currentIndex: -1
}
)",
                    QUrl("file:///installed-consumer.qml"));
  std::unique_ptr<QObject> object(component.create());
  if (!object) {
    std::cerr << component.errorString().toStdString();
    return 4;
  }
  QQmlComponent details(&engine);
  details.setData(R"(
import QtQuick
import Holonight.FileBrowser
Item {
  id: detailsRoot
  width: 800; height: 100
  property alias columns: columns
  property alias row: row
  DetailedColumnLayout { id: columns; availableWidth: detailsRoot.width; gutterWidth: 40; selectionWidth: 30 }
  DetailedListHeader { columns: columns; width: parent.width }
  DetailedListRow {
    id: row
    columns: columns; width: parent.width; filename: "Image"; sizeText: "12 KB"; modifiedText: "Today"
    checked: true; rowIndex: 1; cursorIndex: 1
    selectionContent: Item { implicitHeight: 24 }
    editorContent: Item { objectName: "inlineEditor"; implicitHeight: 24 }
  }
}
)",
                  QUrl("file:///installed-details.qml"));
  std::unique_ptr<QObject> detail_object(details.create());
  if (!detail_object) {
    std::cerr << details.errorString().toStdString();
    return 8;
  }
  auto* columns = detail_object->property("columns").value<QObject*>();
  auto* row = detail_object->property("row").value<QObject*>();
  if (!hasSelectedForeground(row)) {
    return 11;
  }
  for (const auto width : {800, 500, 300}) {
    detail_object->setProperty("width", width);
    QCoreApplication::processEvents();
    if (columns->property("showModified").toBool() != (width >= 640) ||
        columns->property("showSize").toBool() != (width >= 420) || columns->property("nameWidth").toDouble() <= 0) {
      return 9;
    }
  }
  row->setProperty("editing", true);
  QCoreApplication::processEvents();
  auto* editor = row->property("editorItem").value<QObject*>();
  if (editor == nullptr || editor->objectName() != "inlineEditor") {
    return 10;
  }
  auto* view = qobject_cast<QQuickItem*>(object.get());
  if (view == nullptr) {
    return 5;
  }
  view->setProperty("model", QVariant::fromValue(&sorted));
  view->setProperty("currentIndex", 0);
  QQuickWindow window;
  window.resize(320, 200);
  view->setParentItem(window.contentItem());
  window.show();
  QCoreApplication::processEvents();
  if (view->property("selectedPaths").toStringList() != QStringList{"/explicit"}) {
    return 6;
  }
  if (view->property("count").toInt() != 1) {
    return 7;
  }
  auto* current = view->property("currentItem").value<QObject*>();
  if (current == nullptr || current->property("selected").toBool()) {
    return 12;
  }
  view->setProperty("selectedPaths", QStringList{file.fileName()});
  if (!current->property("selected").toBool()) {
    return 13;
  }
  const int result = checkNativeSelection(view, reader, sorted, loop);
  view->setParentItem(nullptr);
  return result;
#else
  return 0;
#endif
}

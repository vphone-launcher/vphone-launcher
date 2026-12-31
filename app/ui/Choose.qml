import QtQuick
import QtQuick.Dialogs
// Picks a project folder or an app's file.
Btn {
    id: c; signal chosen(string path); text: "Choose…"; onClicked: menu.popup(c, 0, height + 4)
    Menus { id: menu; items: [{ text: "Project folder…", go: () => folder.open() }, { text: "App file (.ipa)…", go: () => file.open() }] }
    FolderDialog { id: folder; title: "Choose a project or an .app"; onAccepted: c.chosen(phones.fileOf(selectedFolder)) }
    FileDialog { id: file; title: "Choose an app"; nameFilters: ["iPhone apps (*.ipa)", "All files (*)"]; onAccepted: c.chosen(phones.fileOf(selectedFile)) }
}

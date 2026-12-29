// the page's view of the app: updates, firmware installer, focused-app watcher
const { contextBridge, ipcRenderer } = require("electron");
const on = (ch, cb) => { const f = (e, d) => cb(d); ipcRenderer.on(ch, f); return () => ipcRenderer.removeListener(ch, f); };
contextBridge.exposeInMainWorld("mg75app", {
  isApp: true, platform: process.platform,
  info: () => ipcRenderer.invoke("app:info"),
  checkUpdates: () => ipcRenderer.invoke("upd:check"),
  installApp: () => ipcRenderer.invoke("upd:install"),
  flashKeyboard: id => ipcRenderer.invoke("upd:flash", id),
  onProgress: cb => on("upd:progress", cb),
  onOpen: cb => on("upd:open", cb),
  restart: () => ipcRenderer.invoke("app:restart"),
  onUpdate: cb => on("upd:state", cb),
  onFocus: cb => on("focus:changed", cb),
  focusNow: () => ipcRenderer.invoke("focus:now"),
  flightAppend: items => ipcRenderer.invoke("flight:append", items),
  flightExport: () => ipcRenderer.invoke("flight:export"),
});

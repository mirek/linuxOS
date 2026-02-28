import Gio from 'gi://Gio';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';

const DBUS_IFACE = `
<node>
  <interface name="org.gnome.Shell.Extensions.Asdbctl">
    <method name="Show">
      <arg type="i" direction="in" name="level"/>
    </method>
  </interface>
</node>`;

const DBUS_PATH = '/org/gnome/Shell/Extensions/Asdbctl';

export default class AsdbctlExtension extends Extension {
    enable() {
        this._icon = Gio.Icon.new_for_string('display-brightness-symbolic');
        this._dbus = Gio.DBusExportedObject.wrapJSObject(DBUS_IFACE, this);
        this._dbus.export(Gio.DBus.session, DBUS_PATH);
    }

    disable() {
        this._dbus?.unexport();
        this._dbus = null;
        this._icon = null;
    }

    Show(level) {
        const clamped = Math.max(0, Math.min(100, level)) / 100;
        // GNOME 49 introduced showAll(icon, label, level); 45-48 use show(monitorIndex=-1, icon, label, level).
        if (Main.osdWindowManager.showAll)
            Main.osdWindowManager.showAll(this._icon, 'Brightness', clamped);
        else
            Main.osdWindowManager.show(-1, this._icon, 'Brightness', clamped);
    }
}

#!/usr/bin/env python3
"""A pretend OBD dongle on a Linux computer's Bluetooth (BlueZ), to test
LeafDash's Bluetooth connection at a desk, without the car.

    python3 test/fake_dongle.py [--seconds 600]

It shows up as "OBD-TEST" with the usual ELM327 layout: service FFF0, replies on
FFF1, commands on FFF2. On LeafDash, pick OBD-TEST in the dongle list. Every
step is printed: replies switched on, each command and how it was sent, each
answer. Setup commands get "OK"; car requests get "NO DATA" (there's no car).
It can't show how a real dongle differs from this layout."""
import argparse, time
import dbus, dbus.service, dbus.mainloop.glib
from gi.repository import GLib

ap = argparse.ArgumentParser()
ap.add_argument('--seconds', type=int, default=600)
ap.add_argument('--awkward', action='store_true', help='ignore FFF2; only answer commands sent to FFF3')
args = ap.parse_args()
BASE = '/leafdash/test'
PROPS, OM = 'org.freedesktop.DBus.Properties', 'org.freedesktop.DBus.ObjectManager'
SVC, CHR, ADV = 'org.bluez.GattService1', 'org.bluez.GattCharacteristic1', 'org.bluez.LEAdvertisement1'
UUID = '0000%s-0000-1000-8000-00805f9b34fb'
t0 = time.time()


def say(*a):
    print('%7.2f s ' % (time.time() - t0), *a, flush=True)


class Obj(dbus.service.Object):
    def __init__(self, bus, path, iface, props):
        super().__init__(bus, path)
        self.path, self.iface, self.props = path, iface, props

    @dbus.service.method(PROPS, in_signature='s', out_signature='a{sv}')
    def GetAll(self, iface):
        return self.props

    @dbus.service.signal(PROPS, signature='sa{sv}as')
    def PropertiesChanged(self, iface, changed, invalidated):
        pass


class App(dbus.service.Object):
    def __init__(self, bus, objs):
        super().__init__(bus, BASE)
        self.objs = objs

    @dbus.service.method(OM, out_signature='a{oa{sa{sv}}}')
    def GetManagedObjects(self):
        return {dbus.ObjectPath(o.path): {o.iface: o.props} for o in self.objs}


class Replies(Obj):
    on = False

    @dbus.service.method(CHR)
    def StartNotify(self):
        self.on = True
        say('replies switched ON')

    @dbus.service.method(CHR)
    def StopNotify(self):
        self.on = False
        say('replies switched off (or the link closed)')

    def send(self, text):
        say('   answer', repr(text), '' if self.on else ' NOT SENT: replies were never switched on')
        for i in range(0, len(text) if self.on else 0, 20):
            part = dbus.Array([dbus.Byte(b) for b in text[i:i + 20].encode()], signature='y')
            self.PropertiesChanged(CHR, {'Value': part}, [])


class Commands(Obj):
    buf = ''

    @dbus.service.method(CHR, in_signature='aya{sv}')
    def WriteValue(self, value, options):
        how = {'command': 'without confirmation', 'request': 'with confirmation'}.get(str(options.get('type')), '')
        if args.awkward and self is commands:
            say('ignored on FFF2:', bytes(value))
            return
        self.buf += bytes(value).decode('latin1')
        while '\r' in self.buf:
            cmd, self.buf = self.buf.split('\r', 1)
            cmd = cmd.strip().upper()
            say('command', repr(cmd), how, '(MTU %s)' % options.get('mtu', '?'))
            ver = cmd in ('ATZ', 'ATWS', 'ATI')
            out = 'ELM327 v1.5' if ver else 'OK' if cmd.startswith('AT') else 'NO DATA'
            replies.send(out + '\r\r>')


class Advert(Obj):
    @dbus.service.method(ADV)
    def Release(self):
        pass


dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.SystemBus()
S0 = BASE + '/s0'
service = Obj(bus, S0, SVC, {'UUID': UUID % 'fff0', 'Primary': True})
replies = Replies(bus, S0 + '/c1', CHR, {'UUID': UUID % 'fff1', 'Service': dbus.ObjectPath(S0), 'Flags': dbus.Array(['notify'], signature='s')})
commands = Commands(bus, S0 + '/c2', CHR, {'UUID': UUID % 'fff2', 'Service': dbus.ObjectPath(S0), 'Flags': dbus.Array(['write', 'write-without-response'], signature='s')})
objs = [service, replies, commands]
if args.awkward:
    objs.append(Commands(bus, S0 + '/c3', CHR, dict(commands.props, UUID=UUID % 'fff3')))
app = App(bus, objs)
advert = Advert(bus, BASE + '/adv', ADV, {'Type': 'peripheral', 'LocalName': 'OBD-TEST', 'ServiceUUIDs': dbus.Array([UUID % 'fff0'], signature='s')})

adapter = bus.get_object('org.bluez', '/org/bluez/hci0')
loop = GLib.MainLoop()
failed = []


def fail(what):
    def f(e):
        say(what, 'failed:', e)
        failed.append(what)
        loop.quit()
    return f


def changed(iface, props, inval, path=None):
    if iface == 'org.bluez.Device1' and 'Connected' in props:
        say('something', 'connected' if props['Connected'] else 'disconnected', '(%s)' % path.split('dev_')[-1].replace('_', ':'))


bus.add_signal_receiver(changed, 'PropertiesChanged', PROPS, 'org.bluez', path_keyword='path')
dbus.Interface(adapter, 'org.bluez.GattManager1').RegisterApplication(BASE, {}, reply_handler=lambda: say('dongle service ready'), error_handler=fail('service'))
dbus.Interface(adapter, 'org.bluez.LEAdvertisingManager1').RegisterAdvertisement(advert.path, {}, reply_handler=lambda: say('visible as OBD-TEST'), error_handler=fail('advertising'))
GLib.timeout_add_seconds(args.seconds, loop.quit)
try:
    loop.run()
except KeyboardInterrupt:
    pass
say('stopped')                       # BlueZ removes the service and the advert when we exit
raise SystemExit(1 if failed else 0)

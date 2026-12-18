// Enumerates Bluetooth devices known to BlueZ over the system D-Bus.
//
// libdbus-1 is loaded with dlopen() at runtime rather than linked: it is present on every desktop distro and in the
// Steam Linux Runtime that vrserver runs in, and this way the driver still loads (with name lookup disabled) if it
// somehow isn't. The <dbus/dbus.h> header is only used for type definitions.
#include "Communication/BluezDevices_Linux.h"

#include <dlfcn.h>

#include <type_traits>

#ifdef OPENGLOVES_HAVE_DBUS_HEADERS
#include <dbus/dbus.h>

namespace {
  struct DBusApi {
    void* handle = nullptr;

    decltype(&dbus_error_init) error_init;
    decltype(&dbus_error_free) error_free;
    decltype(&dbus_error_is_set) error_is_set;
    decltype(&dbus_bus_get_private) bus_get_private;
    decltype(&dbus_connection_close) connection_close;
    decltype(&dbus_connection_unref) connection_unref;
    decltype(&dbus_message_new_method_call) message_new_method_call;
    decltype(&dbus_message_unref) message_unref;
    decltype(&dbus_connection_send_with_reply_and_block) send_with_reply_and_block;
    decltype(&dbus_message_iter_init) iter_init;
    decltype(&dbus_message_iter_get_arg_type) iter_get_arg_type;
    decltype(&dbus_message_iter_recurse) iter_recurse;
    decltype(&dbus_message_iter_next) iter_next;
    decltype(&dbus_message_iter_get_basic) iter_get_basic;

    bool Load(std::string& error) {
      if (handle != nullptr) return true;

      handle = dlopen("libdbus-1.so.3", RTLD_NOW | RTLD_LOCAL);
      if (handle == nullptr) {
        error = std::string("could not load libdbus-1.so.3: ") + dlerror();
        return false;
      }

      bool ok = true;
      auto load = [&](auto& fn, const char* name) {
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(dlsym(handle, name));
        if (fn == nullptr) ok = false;
      };

      load(error_init, "dbus_error_init");
      load(error_free, "dbus_error_free");
      load(error_is_set, "dbus_error_is_set");
      load(bus_get_private, "dbus_bus_get_private");
      load(connection_close, "dbus_connection_close");
      load(connection_unref, "dbus_connection_unref");
      load(message_new_method_call, "dbus_message_new_method_call");
      load(message_unref, "dbus_message_unref");
      load(send_with_reply_and_block, "dbus_connection_send_with_reply_and_block");
      load(iter_init, "dbus_message_iter_init");
      load(iter_get_arg_type, "dbus_message_iter_get_arg_type");
      load(iter_recurse, "dbus_message_iter_recurse");
      load(iter_next, "dbus_message_iter_next");
      load(iter_get_basic, "dbus_message_iter_get_basic");

      if (!ok) {
        error = "libdbus-1.so.3 is missing required symbols";
        dlclose(handle);
        handle = nullptr;
      }
      return ok;
    }
  };

  DBusApi& Api() {
    static DBusApi api;
    return api;
  }

  // Parses one a{sv} of org.bluez.Device1 properties.
  void ParseDeviceProperties(DBusApi& api, DBusMessageIter* props, BluezDevice& device) {
    while (api.iter_get_arg_type(props) == DBUS_TYPE_DICT_ENTRY) {
      DBusMessageIter entry, variant;
      api.iter_recurse(props, &entry);

      const char* key = nullptr;
      api.iter_get_basic(&entry, &key);
      api.iter_next(&entry);
      api.iter_recurse(&entry, &variant);

      const int type = api.iter_get_arg_type(&variant);
      const std::string k = key != nullptr ? key : "";

      if (type == DBUS_TYPE_STRING && (k == "Address" || k == "Name" || k == "Alias")) {
        const char* value = nullptr;
        api.iter_get_basic(&variant, &value);
        if (k == "Address") device.address = value;
        if (k == "Name") device.name = value;
        if (k == "Alias") device.alias = value;
      } else if (type == DBUS_TYPE_BOOLEAN && (k == "Paired" || k == "Connected" || k == "Bonded")) {
        dbus_bool_t value = 0;
        api.iter_get_basic(&variant, &value);
        if (k == "Paired" || k == "Bonded") device.paired = device.paired || value != 0;
        if (k == "Connected") device.connected = value != 0;
      }

      api.iter_next(props);
    }
  }
}  // namespace

bool GetBluezDevices(std::vector<BluezDevice>& devices, std::string& error) {
  DBusApi& api = Api();
  if (!api.Load(error)) return false;

  DBusError dbusError;
  api.error_init(&dbusError);

  // private connection so we never interfere with anything else in the process using the shared one
  DBusConnection* connection = api.bus_get_private(DBUS_BUS_SYSTEM, &dbusError);
  if (connection == nullptr || api.error_is_set(&dbusError)) {
    error = std::string("could not connect to the system bus: ") + (dbusError.message ? dbusError.message : "unknown error");
    api.error_free(&dbusError);
    return false;
  }

  DBusMessage* request = api.message_new_method_call("org.bluez", "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects");
  DBusMessage* reply = api.send_with_reply_and_block(connection, request, 3000, &dbusError);
  api.message_unref(request);

  if (reply == nullptr || api.error_is_set(&dbusError)) {
    error = std::string("BlueZ did not answer (is bluetooth.service running?): ") + (dbusError.message ? dbusError.message : "unknown error");
    api.error_free(&dbusError);
    api.connection_close(connection);
    api.connection_unref(connection);
    return false;
  }

  // a{oa{sa{sv}}}
  DBusMessageIter root, objects;
  if (api.iter_init(reply, &root) && api.iter_get_arg_type(&root) == DBUS_TYPE_ARRAY) {
    api.iter_recurse(&root, &objects);

    while (api.iter_get_arg_type(&objects) == DBUS_TYPE_DICT_ENTRY) {
      DBusMessageIter object, interfaces;
      api.iter_recurse(&objects, &object);
      api.iter_next(&object);  // skip object path
      api.iter_recurse(&object, &interfaces);

      while (api.iter_get_arg_type(&interfaces) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter iface, props;
        api.iter_recurse(&interfaces, &iface);

        const char* interfaceName = nullptr;
        api.iter_get_basic(&iface, &interfaceName);
        api.iter_next(&iface);

        if (interfaceName != nullptr && std::string(interfaceName) == "org.bluez.Device1") {
          api.iter_recurse(&iface, &props);
          BluezDevice device;
          ParseDeviceProperties(api, &props, device);
          if (!device.address.empty()) devices.push_back(device);
        }

        api.iter_next(&interfaces);
      }

      api.iter_next(&objects);
    }
  }

  api.message_unref(reply);
  api.connection_close(connection);
  api.connection_unref(connection);
  return true;
}

#else

bool GetBluezDevices(std::vector<BluezDevice>&, std::string& error) {
  error = "driver was built without D-Bus headers; configure the glove's Bluetooth address (AA:BB:CC:DD:EE:FF) instead of its name";
  return false;
}

#endif

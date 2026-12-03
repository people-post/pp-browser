#include "gui/SettingsOwnDevices.h"

#include "core/base/DeviceName.h"
#include "foundation/i18n/LocalizationService.h"
#include "common/runtime/AppRuntime.h"
#include "common/PbrCompat.h"
#include "gui/UserFeedback.h"
#include "gui/shell/DataModelHost.h"
#include "lib/ui/DataEvent.h"

#include <ui/data/DataModelHandle.h>

#include <utility>

namespace pbr {

SettingsOwnDevices::SettingsOwnDevices(const SettingsCommands& commands, const ShellFeedbackPorts& feedback,
                                       std::function<void(const Error&)> report_failure)
    : commands_(commands), feedback_(feedback), report_failure_(std::move(report_failure)) {}

SettingsOwnDevices::~SettingsOwnDevices() {
  *alive_ = false;
  if (watching_ && commands_.watch_own_devices) {
    commands_.watch_own_devices(nullptr);
  }
}

void SettingsOwnDevices::Bind(ui::DataModelConstructor& ctor) {
  if (auto row = ctor.RegisterStruct<Row>()) {
    row.RegisterMember("peer_id", &Row::peer_id);
    row.RegisterMember("name", &Row::name);
    row.RegisterMember("is_this_device", &Row::is_this_device);
    row.RegisterMember("is_main", &Row::is_main);
    row.RegisterMember("can_manage", &Row::can_manage);
  }
  ctor.RegisterArray<std::vector<Row>>();
  ctor.Bind("own_device_rows", &rows_);
  ctor.Bind("own_devices_shown", &shown_);
  ctor.Bind("own_devices_signed_out", &signed_out_);
  ctor.Bind("own_devices_not_main", &not_main_);
  ctor.Bind("own_has_other_devices", &has_others_);
  ctor.Bind("own_main_note", &main_note_);
  ctor.Bind("own_list_getting", &list_getting_);
  ctor.Bind("own_list_missing", &list_missing_);
  ctor.BindEventCallback("start_new_device_list", DataEvent<>([this]() { StartNewList(); }));
  ctor.BindEventCallback("remove_own_device", DataEvent<int>([this](const int index) { Remove(index); }));
  ctor.BindEventCallback("make_main_device", DataEvent<int>([this](const int index) { MakeMain(index); }));
  ctor.BindEventCallback("rename_own_device", DataEvent<int>([this](const int index) { Rename(index); }));
  ctor.BindEventCallback("open_own_device_actions",
                         [this](ui::DataModelHandle /*model*/, ui::Event& ev, const ui::VariantList& args) {
                           if (const auto index = EventArgAsInt(args, 0)) {
                             ShowDeviceActions(ev, *index);
                           }
                         });
}

void SettingsOwnDevices::Refresh() {
  if (!commands_.own_devices) {
    Show(Error("Messaging is not ready"));
    return;
  }
  Watch();
  const uint64_t count = ++refresh_count_;
  std::weak_ptr<bool> alive = alive_;
  // The port copied here, on the UI thread: the commands are bound anew (a quit, a profile reset) on this thread only.
  AppRuntime::PostWorkerNormal([this, count, alive, list = commands_.own_devices]() {
    auto listed = list();
    AppRuntime::PostUI([this, count, alive, listed = std::move(listed)]() mutable {
      if (auto live = alive.lock(); live && *live && count == refresh_count_) {
        Show(std::move(listed));
      }
    });
  });
}

void SettingsOwnDevices::Watch() {
  if (!commands_.watch_own_devices) {
    return; // set again at every read: the ports may have been bound anew (a profile reset)
  }
  watching_ = true;
  std::weak_ptr<bool> alive = alive_;
  commands_.watch_own_devices([this, alive]() {
    AppRuntime::PostUI([this, alive]() {
      if (auto live = alive.lock(); live && *live) {
        Refresh();
      }
    });
  });
}

void SettingsOwnDevices::StartNewList() {
  if (!list_missing_ || !feedback_.show_confirm) {
    return;
  }
  if (!commands_.start_new_device_list) {
    report_failure_(Error("Messaging is not ready"));
    return;
  }
  const auto& show_confirm =
      feedback_.show_confirm_destructive ? feedback_.show_confirm_destructive : feedback_.show_confirm;
  show_confirm(
      Tr("settings.security.devices.new_list_confirm_title"), Tr("settings.security.devices.new_list_confirm_message"),
      [this, start = commands_.start_new_device_list](const bool ok) {
        if (!ok) {
          return;
        }
        std::weak_ptr<bool> alive = alive_;
        AppRuntime::PostWorkerNormal([this, alive, start]() {
          Roe<void> started = start();
          AppRuntime::PostUI([this, alive, started = std::move(started)]() {
            if (auto live = alive.lock(); !live || !*live) {
              return;
            }
            Refresh();
            if (!started) {
              report_failure_(started.error());
              return;
            }
            UserFeedback::Ok(Tr("settings.security.devices.new_list_started"));
          });
        });
      },
      Tr("settings.security.devices.new_list_confirm_ok"));
}

void SettingsOwnDevices::Show(Roe<OwnDevicesView> listed) {
  // Messaging not up (or no account yet): nothing to show, and nothing to report — Security still opens.
  view_ = listed ? std::move(*listed) : OwnDevicesView{};
  rows_.clear();
  rows_.reserve(view_.devices.size());
  for (const OwnDeviceView& device : view_.devices) {
    rows_.push_back({.peer_id = device.peer_id.c_str(),
                     .name = device.name.c_str(),
                     .is_this_device = device.is_this_device,
                     .is_main = device.is_main,
                     .can_manage = device.can_manage});
  }
  shown_ = !rows_.empty() || view_.signed_out;
  signed_out_ = view_.signed_out;
  list_getting_ = view_.pending == OwnListPending::Getting;
  list_missing_ = view_.pending == OwnListPending::NotFound;
  not_main_ = shown_ && !view_.this_is_main;
  has_others_ = false;
  for (const OwnDeviceView& device : view_.devices) {
    has_others_ = has_others_ || !device.is_this_device;
  }
  main_note_ = "";
  if (not_main_) {
    for (const OwnDeviceView& device : view_.devices) {
      if (device.is_main && !device.is_this_device && device.named) {
        main_note_ = Tr("settings.security.devices.main_is", {{"name", device.name}}).c_str();
      }
    }
  }
  DataModelHost& host = DataModelHost::Instance();
  host.Dirty("settings", "own_main_note");
  host.Dirty("settings", "own_device_rows");
  host.Dirty("settings", "own_devices_shown");
  host.Dirty("settings", "own_devices_signed_out");
  host.Dirty("settings", "own_devices_not_main");
  host.Dirty("settings", "own_has_other_devices");
  host.Dirty("settings", "own_list_getting");
  host.Dirty("settings", "own_list_missing");
}

const OwnDeviceView* SettingsOwnDevices::ManageableAt(const int index) const {
  if (index < 0 || index >= static_cast<int>(view_.devices.size())) {
    return nullptr;
  }
  const OwnDeviceView& device = view_.devices[static_cast<size_t>(index)];
  return device.can_manage ? &device : nullptr;
}

const OwnDeviceView* SettingsOwnDevices::RenameableById(const std::string& peer_id) const {
  for (const OwnDeviceView& device : view_.devices) {
    if (device.peer_id == peer_id) {
      return device.is_this_device || device.can_manage ? &device : nullptr;
    }
  }
  return nullptr;
}

const OwnDeviceView* SettingsOwnDevices::ManageableById(const std::string& peer_id) const {
  for (const OwnDeviceView& device : view_.devices) {
    if (device.peer_id == peer_id) {
      return device.can_manage ? &device : nullptr;
    }
  }
  return nullptr;
}

void SettingsOwnDevices::Remove(const int index) {
  if (const OwnDeviceView* device = ManageableAt(index)) {
    RemoveById(device->peer_id);
  }
}

void SettingsOwnDevices::MakeMain(const int index) {
  if (const OwnDeviceView* device = ManageableAt(index)) {
    MakeMainById(device->peer_id);
  }
}

void SettingsOwnDevices::Rename(const int index) {
  if (index >= 0 && index < static_cast<int>(view_.devices.size())) {
    RenameById(view_.devices[static_cast<size_t>(index)].peer_id);
  }
}

void SettingsOwnDevices::RenameById(const std::string& peer_id) {
  const OwnDeviceView* device = RenameableById(peer_id);
  if (!device) {
    UserFeedback::Note(Tr("settings.security.devices.list_changed"));
    return;
  }
  if (!feedback_.show_prompt) {
    return;
  }
  feedback_.show_prompt(Tr("settings.security.devices.rename_title"), Tr("settings.security.devices.rename_prompt"),
                        device->named ? device->name : std::string(),
                        [this, peer_id](const bool ok, const std::string& value) {
                          // Nothing left of the input after cleaning (empty, blanks): a cancel — nothing written, nothing said.
                          const std::string name = NormalizeDeviceName(value);
                          if (!ok || name.empty()) {
                            return;
                          }
                          // The list may have changed while the dialog was open: look the device up again.
                          if (!RenameableById(peer_id)) {
                            UserFeedback::Note(Tr("settings.security.devices.list_changed"));
                            return;
                          }
                          if (!commands_.rename_device) {
                            report_failure_(Error("Messaging is not ready"));
                            return;
                          }
                          AppRuntime::PostWorkerNormal([this, peer_id, name, rename = commands_.rename_device]() {
                            Roe<void> renamed = rename(peer_id, name);
                            AppRuntime::PostUI([this, renamed = std::move(renamed)]() {
                              Refresh();
                              if (!renamed) {
                                report_failure_(renamed.error());
                                return;
                              }
                              UserFeedback::Ok(Tr("settings.security.devices.renamed"));
                            });
                          });
                        });
}

void SettingsOwnDevices::RemoveById(const std::string& peer_id) {
  ConfirmChange(peer_id, Tr("settings.security.devices.remove_confirm_title"),
                "settings.security.devices.remove_confirm_message", Tr("settings.security.devices.remove_confirm_ok"),
                commands_.remove_own_device, Tr("settings.security.devices.removed"), true);
}

void SettingsOwnDevices::MakeMainById(const std::string& peer_id) {
  ConfirmChange(peer_id, Tr("settings.security.devices.make_main_confirm_title"),
                "settings.security.devices.make_main_confirm_message",
                Tr("settings.security.devices.make_main_confirm_ok"), commands_.make_main_device,
                Tr("settings.security.devices.made_main"));
}

std::vector<ContextMenuAction> SettingsOwnDevices::DeviceActions(const int index) {
  std::vector<ContextMenuAction> actions;
  const OwnDeviceView* device = ManageableAt(index);
  if (!device) {
    return actions;
  }
  // The sheet acts on the device it was opened for, not on a list position the list may have left by then.
  const std::string peer_id = device->peer_id;
  actions.push_back({.id = "own_device_rename",
                     .label = Tr("settings.security.devices.rename"),
                     .enabled = {},
                     .run = [this, peer_id]() { RenameById(peer_id); }});
  actions.push_back({.id = "own_device_make_main",
                     .label = Tr("settings.security.devices.make_main"),
                     .enabled = {},
                     .run = [this, peer_id]() { MakeMainById(peer_id); }});
  ContextMenuAction remove{.id = "own_device_remove",
                           .label = Tr("settings.security.devices.remove"),
                           .enabled = {},
                           .run = [this, peer_id]() { RemoveById(peer_id); }};
  remove.danger = true;
  actions.push_back(std::move(remove));
  ContextMenuAction cancel{"own_device_cancel", Tr("common.cancel"), nullptr, []() {}};
  cancel.cancel = true;
  actions.push_back(std::move(cancel));
  return actions;
}

void SettingsOwnDevices::ShowDeviceActions(ui::Event& ev, const int index) {
  std::vector<ContextMenuAction> actions = DeviceActions(index);
  if (actions.empty()) {
    return;
  }
  ContextMenuHost::Instance().ShowActions(MenuPositionBelowEvent(ev), std::move(actions), {},
                                          view_.devices[static_cast<size_t>(index)].name);
}

void SettingsOwnDevices::ConfirmChange(const std::string& peer_id, const std::string& title, const char* message_key,
                                       const std::string& ok_label,
                                       std::function<Roe<void>(const std::string& peer_id)> change,
                                       const std::string& done, const bool destructive) {
  const OwnDeviceView* device = ManageableById(peer_id);
  if (!device) {
    UserFeedback::Note(Tr("settings.security.devices.list_changed"));
    return;
  }
  if (!feedback_.show_confirm) {
    return;
  }
  if (!change) {
    report_failure_(Error("Messaging is not ready"));
    return;
  }
  const std::string message = Tr(message_key, {{"device", device->name}});
  const auto& show_confirm =
      destructive && feedback_.show_confirm_destructive ? feedback_.show_confirm_destructive : feedback_.show_confirm;
  show_confirm(
      title, message,
      [this, peer_id, change = std::move(change), done](const bool ok) {
        if (!ok) {
          return;
        }
        // The list may have changed while the dialog was open: look the device up again.
        if (!ManageableById(peer_id)) {
          UserFeedback::Note(Tr("settings.security.devices.list_changed"));
          return;
        }
        AppRuntime::PostWorkerNormal([this, peer_id, change, done]() {
          Roe<void> changed = change(peer_id);
          AppRuntime::PostUI([this, changed = std::move(changed), done]() {
            Refresh();
            if (!changed) {
              report_failure_(changed.error());
              return;
            }
            UserFeedback::Ok(done);
          });
        });
      },
      ok_label);
}

} // namespace pbr

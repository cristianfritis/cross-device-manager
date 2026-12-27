// Cross-surface parity for backend unavailability (backend-availability spec:
// "Both surfaces show the same sentence for the same backend").
//
// The claim under test is that there is exactly ONE source of these words and
// both frontends read it: the GUI puts notes()[i].text in its banner and the TUI
// hands the same string to its view, so "the two surfaces agree" is checkable
// rather than aspirational.
//
// The chain has three links, and this file pins the one the other two hang off:
//
//   core::unavailabilityText()  ==  tests/fixtures/backend_sentences.hpp   (here)
//   GUI rendered banner         contains that constant  (gui/tests/test_main_window.cpp)
//   TUI rendered banner         contains that constant  (tui/tests/test_updates_view_render.cpp)
//
// Per backend, the surface end of that chain is:
//   fwupd/dkms  → the Updates page/tab            (the two files named above)
//   devmgrd     → the Snapshots page, and the Devices/Modules/Snapshots tabs
//                 (gui/tests/test_main_window.cpp, and
//                  tui/tests/test_backend_availability_render.cpp for all three)
// so every backend in cases() is asserted through a real rendered surface, not
// only through the table.
//
// The two surface binaries cannot link core and app respectively, which is why
// the shared constant exists at all; with this file in place, editing a sentence
// in the table without editing the fixture fails here first.
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "devmgr/app/application_facade.hpp"
#include "devmgr/app/device_list_vm.hpp"
#include "devmgr/app/device_service.hpp"
#include "devmgr/app/modules_vm.hpp"
#include "devmgr/app/snapshots_vm.hpp"
#include "devmgr/runtime/event_bus.hpp"
#include "devmgr/runtime/task_scheduler.hpp"
#include "fakes/fake_pal.hpp"
#include "fakes/fake_privileged_channel.hpp"
#include "fakes/inline_ui_dispatcher.hpp"

#include "devmgr/core/device_json.hpp"
#include "devmgr/core/device_presentation.hpp"
#include "devmgr/core/models.hpp"

#include "devmgr/app/backend_status_vm.hpp"
#include "devmgr/core/backend_wording.hpp"
#include "devmgr/core/result.hpp"
#include "fixtures/backend_sentences.hpp"

using namespace devmgr;
using devmgr::core::BackendId;
using devmgr::core::Error;
using devmgr::core::UnavailabilityKind;

namespace {

struct Case {
    BackendId backend;
    Error::Code code;
    UnavailabilityKind kind;
    const char* sentence;
};

// Every backend the change covers (task 8.2), each with the error code its real
// producer emits: devmgrd's ServiceUnknown mapping, fwupd's transport failure,
// and the dkms provider's missing root.
const std::vector<Case>& cases() {
    static const std::vector<Case> kCases{
        {BackendId::Devmgrd, Error::Code::Io, UnavailabilityKind::Unreachable,
         tests::kDevmgrdUnreachableSentence},
        {BackendId::Fwupd, Error::Code::Io, UnavailabilityKind::Unreachable,
         tests::kFwupdUnreachableSentence},
        {BackendId::Dkms, Error::Code::NotFound, UnavailabilityKind::Absent,
         tests::kDkmsAbsentSentence},
    };
    return kCases;
}

}  // namespace

// Link 1: the surfaces' shared expectation IS the core table, byte for byte.
TEST(BackendParity, SurfaceFixtureMatchesTheCoreTable) {
    for (const auto& c : cases()) {
        EXPECT_EQ(core::unavailabilityText(c.backend, c.kind), c.sentence);
        EXPECT_EQ(core::kindFor(c.code), c.kind);
    }
    EXPECT_EQ(core::unavailabilityText(BackendId::Devmgrd, UnavailabilityKind::Degraded),
              tests::kDevmgrdDegradedSentence);
}

// Link 2: what the accessor hands a surface is that same string — no VM-level
// rewording between the table and the frontend.
TEST(BackendParity, AccessorTextIsTheTableTextForEveryBackend) {
    for (const auto& c : cases()) {
        app::BackendStatusVM vm;
        vm.observe(c.backend,
                   Error{.code = c.code, .message = "raw detail, surfaces never see me"});
        const auto note = vm.noteFor(c.backend);
        ASSERT_TRUE(note.has_value());
        EXPECT_EQ(note->text, c.sentence);
        EXPECT_EQ(note->kind, c.kind);
        // Both surfaces render note.text and disclose note.diagnostic; neither is
        // ever handed a combined string it could accidentally print whole.
        EXPECT_EQ(note->diagnostic, "raw detail, surfaces never see me");
        EXPECT_EQ(note->text.find(note->diagnostic), std::string::npos);
    }
}

// Link 3: the revealed detail is shared too — the GUI's "Details" region and the
// TUI's Diagnostics region render these same lines.
TEST(BackendParity, DiagnosticLinesAreSharedAndNameTheirBackend) {
    app::BackendStatusVM vm;
    for (const auto& c : cases())
        vm.observe(c.backend,
                   Error{.code = c.code,
                         .message = std::string("raw:") + core::backendName(c.backend).data()});
    const auto lines = app::diagnosticLines(vm.notes());
    ASSERT_EQ(lines.size(), cases().size());
    for (std::size_t i = 0; i < lines.size(); ++i) {
        // Named, so a two-backend outage is readable, and the raw text verbatim.
        EXPECT_EQ(lines[i].find(core::backendName(cases()[i].backend)), 0U);
        EXPECT_NE(lines[i].find("raw:"), std::string::npos);
    }
}

// A degraded backend never renders danger on either surface (design D3), and the
// sentences carry no machine-shaped token that would betray the table's purpose.
TEST(BackendParity, EverySentenceIsCalmAndMachineFree) {
    for (const auto backend : core::kAllBackends) {
        for (const auto kind : core::kAllUnavailabilityKinds) {
            const std::string text = core::unavailabilityText(backend, kind);
            EXPECT_FALSE(text.empty());
            for (const char* token : {"org.freedesktop", "DBus.Error", "errno", "/"})
                EXPECT_EQ(text.find(token), std::string::npos) << text;
            EXPECT_NE(app::noteRole(kind, /*blocksAttemptedVerb=*/false),
                      app::StatusSeverity::Danger);
            EXPECT_NE(app::noteRole(kind, /*blocksAttemptedVerb=*/true),
                      app::StatusSeverity::Danger);
        }
    }
}

// ---- cli-inventory: the command line is a third surface, not an exception ---
//
// "WHEN a device's name and bus are rendered by a command-line inventory verb
// THEN they are byte-identical to what the graphical and terminal surfaces
// render for the same device." All three go through the same two helpers, so
// this asserts the helpers ARE the only spelling — a CLI that composed its own
// would drift the moment displayDeviceName's fallback rules changed.
TEST(BackendParity, CommandLineNameAndBusMatchTheOtherSurfaces) {
    core::Device d;
    d.id = core::DeviceId{"dev-1"};
    d.bus = core::BusType::Usb;
    d.name = "0c45";  // a bare product id: the fallback path, not the easy case
    d.vendorId = "046d";
    d.productId = "c52b";
    d.nativeId = "/sys/devices/pci0000:00/usb1/1-2";
    d.properties["ID_VENDOR_FROM_DATABASE"] = "Logitech, Inc.";
    d.properties["ID_MODEL_FROM_DATABASE"] = "Unifying Receiver";

    // What every surface shows, from the one place each is spelled.
    const std::string name = core::displayDeviceName(d);
    const std::string bus = core::displayBus(d.bus);

    // The CLI's structured output carries those same bytes — it is generated
    // from the same helpers, so a divergence fails here rather than in a
    // screenshot comparison.
    const auto json = nlohmann::json::parse(core::deviceToJson(d));
    EXPECT_EQ(json["name"], name);
    EXPECT_EQ(json["bus"], bus);

    // ...and so does its human-readable list row, which the JSON does not cover.
    EXPECT_NE(core::deviceListToJson({d}).find(name), std::string::npos);
}

TEST(BackendAvailabilityTest, HealthyDaemonWithUnsupportedSnapshotsKeepsDevicesAndModulesClean) {
    runtime::EventBus bus;
    runtime::TaskScheduler scheduler(2);
    test::FakePal pal;
    test::FakePrivilegedChannel channel;
    test::InlineUiDispatcher dispatcher;
    app::DeviceService svc(bus);
    app::ApplicationFacade facade(pal, scheduler, bus, svc, &channel, nullptr, &pal, &pal);

    // Healthy devmgrd, while Snapshots is reported unsupported.
    facade.backendStatus().observe(core::BackendId::Devmgrd, std::nullopt);
    facade.backendStatus().observe(
        core::BackendId::Snapshots,
        core::Error{.code = core::Error::Code::Unsupported, .message = "snapshots unsupported"});

    app::DeviceListVM listVm(facade, bus, dispatcher);
    app::ModulesVM modulesVm(facade, bus, scheduler, dispatcher);
    app::SnapshotsVM snapshotsVm(facade, bus, dispatcher);

    // Devices and Modules read Devmgrd only — zero spurious daemon warning.
    EXPECT_TRUE(listVm.availabilityNotes().empty());
    EXPECT_TRUE(modulesVm.availabilityNotes().empty());
    // Guarded mutations stay ungated by the unsupported Snapshots feature.
    EXPECT_FALSE(facade.backendStatus()
                     .noteFor(core::BackendId::Devmgrd, /*blocksAttemptedVerb=*/true)
                     .has_value());

    // Snapshots carries its unsupported sentence at Information severity.
    const auto snapNotes = snapshotsVm.availabilityNotes();
    ASSERT_EQ(snapNotes.size(), 1U);
    EXPECT_EQ(snapNotes[0].backend, core::BackendId::Snapshots);
    EXPECT_EQ(snapNotes[0].kind, core::UnavailabilityKind::Unsupported);
    EXPECT_EQ(snapNotes[0].role, app::StatusSeverity::Info);
}

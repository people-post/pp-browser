// Return / Enter in a message box: decided by the input method. The on-screen keyboard's Return is a line break; a
// hardware keyboard's Enter sends and Shift+Enter is a line break; an Enter that confirms an IME candidate is neither.
// No device: the soft-keyboard state and the send are injected, the IME composition is the engine's own handler.
#include "gui/chat/ComposerReturnKey.h"
#include "lib/ui/InputCoordinator.h"

#include <ui/base/Input.h>
#include <ui/base/TextInputMethodEditor.h>
#include <ui/core/Core.h>
#include <ui/dom/Context.h>
#include <ui/dom/Element.h>
#include <ui/dom/ElementDocument.h>
#include <ui/paint/RenderInterface.h>
#include <ui/widgets/ElementFormControlTextArea.h>
#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace pbr {
namespace {

TEST(DecideComposerReturnTest, EveryCombination) {
  // (soft keyboard, shift, composing) -> action
  EXPECT_EQ(DecideComposerReturn(false, false, false), ComposerReturn::Send);
  EXPECT_EQ(DecideComposerReturn(false, true, false), ComposerReturn::Newline);
  EXPECT_EQ(DecideComposerReturn(true, false, false), ComposerReturn::Newline);
  EXPECT_EQ(DecideComposerReturn(true, true, false), ComposerReturn::Newline);
  for (const bool soft : {false, true}) {
    for (const bool shift : {false, true}) {
      EXPECT_EQ(DecideComposerReturn(soft, shift, true), ComposerReturn::Ignore);
    }
  }
}

class NullRender : public ui::RenderInterface {
public:
  ui::CompiledGeometryHandle CompileGeometry(ui::Span<const ui::Vertex>, ui::Span<const int>) override { return 1; }
  void RenderGeometry(ui::CompiledGeometryHandle, ui::Vector2f, ui::TextureHandle) override {}
  void ReleaseGeometry(ui::CompiledGeometryHandle) override {}
  ui::TextureHandle LoadTexture(ui::Vector2i&, const ui::String&) override { return 0; }
  ui::TextureHandle GenerateTexture(ui::Span<const ui::byte>, ui::Vector2i) override { return 1; }
  void ReleaseTexture(ui::TextureHandle) override {}
  void EnableScissorRegion(bool) override {}
  void SetScissorRegion(ui::Rectanglei) override {}
};

class ComposerReturnKeyTest : public ::testing::Test {
protected:
  void SetUp() override {
    ui::SetRenderInterface(&renderer_);
    ui::SetTextInputHandler(&ime_);
    initialized_ = ui::Initialise();
    ASSERT_TRUE(initialized_);
    context_ = ui::CreateContext("composer-return-key-test", {400, 400});
    ASSERT_NE(context_, nullptr);
    document_ = context_->LoadDocumentFromMemory(
        "<rml><head><style>body { display: block; width: 400px; height: 400px; } "
        "textarea, input { display: block; width: 200px; height: 60px; }</style></head><body>"
        "<textarea id='draft-input'></textarea><textarea id='ps-text'></textarea>"
        "<textarea id='ask-ai-input'></textarea><input id='search-input' type='text'/></body></rml>");
    ASSERT_NE(document_, nullptr);
    document_->Show();
    context_->Update();

    ComposerReturnPorts ports;
    ports.soft_keyboard_showing = [this] { return soft_keyboard_; };
    ports.ime_composing = [](ui::Context* context) { return ImeIsComposing(context); };
    for (const char* id : {"draft-input", "ps-text"}) {
      ComposerReturnPorts box = ports;
      const std::string box_id = id;
      box.in_box = [box_id](ui::Context* context) {
        ui::Element* focus = context->GetFocusElement();
        return focus && focus->GetId() == box_id;
      };
      box.send = [this, box_id]() { sent_.push_back(box_id); };
      for (const auto key : {ui::Input::KI_RETURN, ui::Input::KI_NUMPADENTER}) {
        input_.Register(ComposerReturnBinding(key, box));
      }
    }
  }

  void TearDown() override {
    if (context_) {
      ui::RemoveContext("composer-return-key-test");
    }
    if (initialized_) {
      ui::Shutdown();
    }
    ui::SetTextInputHandler(nullptr);
    ui::SetRenderInterface(nullptr);
  }

  ui::ElementFormControlTextArea* Focus(const char* id) {
    ui::Element* element = document_->GetElementById(id);
    EXPECT_NE(element, nullptr) << id;
    element->Focus();
    EXPECT_EQ(context_->GetFocusElement(), element) << id;
    return static_cast<ui::ElementFormControlTextArea*>(element);
  }

  /**
   * What the app does with a key: its bindings first, then (when they let it go) the text field.
   *
   * The composing guard below is a HAND-WRITTEN COPY of the pinned UI library's SDL backend (Platform_SDL.cpp,
   * event_key_down: a key during an IME composition is dropped, and Return then types '\n' itself). That function
   * handles raw SDL events from a real SDL window and the library's global IME object; this repo's tests cannot feed it
   * a key (and `_deps` is not ours to edit), so what the IME test checks here is our binding (ImeIsComposing, which is
   * the real function) plus this copy, not the backend. If the library changes that code, this copy must be updated.
   */
  void Press(int key, int modifiers = 0) {
    const auto id = static_cast<ui::Input::KeyIdentifier>(key);
    if (!input_.ProcessKeyDown(context_, id, modifiers, /*priority_phase=*/true)) {
      return;
    }
    // The SDL backend's key handler: the key to the context, and a Return then types the line break itself — unless an
    // IME composition is up, when the key belongs to the IME.
    if (ime_.IsComposing()) {
      return;
    }
    context_->ProcessKeyDown(id, modifiers);
    if (id == ui::Input::KI_RETURN || id == ui::Input::KI_NUMPADENTER) {
      context_->ProcessTextInput('\n');
    }
  }

  NullRender renderer_;
  ui::TextInputMethodEditor ime_;
  bool initialized_ = false;
  ui::Context* context_ = nullptr;
  ui::ElementDocument* document_ = nullptr;
  InputCoordinator input_;
  bool soft_keyboard_ = false;
  std::vector<std::string> sent_;
};

TEST_F(ComposerReturnKeyTest, HardwareEnterSendsAndAddsNoLine) {
  for (const char* id : {"draft-input", "ps-text"}) {
    SCOPED_TRACE(id);
    sent_.clear();
    auto* box = Focus(id);
    box->SetValue("hello");
    context_->ProcessTextInput("");
    Press(ui::Input::KI_RETURN);
    EXPECT_EQ(sent_, std::vector<std::string>{id});
    EXPECT_EQ(std::string(box->GetValue().c_str()), "hello");
    Press(ui::Input::KI_NUMPADENTER);
    EXPECT_EQ(sent_.size(), 2u);
    EXPECT_EQ(std::string(box->GetValue().c_str()), "hello");
  }
}

TEST_F(ComposerReturnKeyTest, HardwareShiftEnterAddsALineAndDoesNotSend) {
  for (const char* id : {"draft-input", "ps-text"}) {
    SCOPED_TRACE(id);
    auto* box = Focus(id);
    box->SetValue("ab");
    box->SetSelectionRange(1, 1); // the caret between a and b
    Press(ui::Input::KI_RETURN, ui::Input::KM_SHIFT);
    EXPECT_TRUE(sent_.empty());
    EXPECT_EQ(std::string(box->GetValue().c_str()), "a\nb");
  }
}

TEST_F(ComposerReturnKeyTest, SoftKeyboardReturnAddsALineAtTheCaretAndDoesNotSend) {
  soft_keyboard_ = true;
  for (const char* id : {"draft-input", "ps-text"}) {
    for (const int key : {ui::Input::KI_RETURN, ui::Input::KI_NUMPADENTER}) {
      SCOPED_TRACE(id);
      auto* box = Focus(id);
      box->SetValue("ab");
      box->SetSelectionRange(1, 1);
      Press(key);
      EXPECT_TRUE(sent_.empty());
      EXPECT_EQ(std::string(box->GetValue().c_str()), "a\nb");
    }
  }
}

TEST_F(ComposerReturnKeyTest, TheSoftKeyboardGoingAwayGivesBackEnterToSend) {
  soft_keyboard_ = true;
  Focus("draft-input")->SetValue("hi");
  Press(ui::Input::KI_RETURN);
  EXPECT_TRUE(sent_.empty());
  soft_keyboard_ = false;
  Press(ui::Input::KI_RETURN);
  EXPECT_EQ(sent_.size(), 1u);
}

TEST_F(ComposerReturnKeyTest, AnImeConfirmingEnterNeitherSendsNorAddsALine) {
  for (const bool soft : {false, true}) {
    SCOPED_TRACE(soft);
    soft_keyboard_ = soft;
    sent_.clear();
    auto* box = Focus("draft-input");
    box->SetValue("");
    ime_.SetComposition("ni", -1);
    ASSERT_TRUE(ime_.IsComposing());
    // The binding lets the key go on; the backend's guard (a key during a composition belongs to the IME) keeps it from
    // the field.
    Press(ui::Input::KI_RETURN);
    EXPECT_TRUE(sent_.empty());
    EXPECT_EQ(std::string(box->GetValue().c_str()), "ni");
    ime_.Cancel();
    ASSERT_FALSE(ime_.IsComposing());
  }
}

TEST_F(ComposerReturnKeyTest, OtherFieldsKeepTheirOwnEnter) {
  for (const char* id : {"ask-ai-input", "search-input"}) {
    SCOPED_TRACE(id);
    Focus(id);
    EXPECT_TRUE(input_.ProcessKeyDown(context_, ui::Input::KI_RETURN, 0, true)); // not taken
    EXPECT_TRUE(sent_.empty());
  }
}

TEST_F(ComposerReturnKeyTest, TheAskAiBoxTakesReturnAsALineOnEveryKeyboard) {
  for (const bool soft : {false, true}) {
    soft_keyboard_ = soft;
    auto* box = Focus("ask-ai-input");
    box->SetValue("ab");
    box->SetSelectionRange(1, 1);
    Press(ui::Input::KI_RETURN);
    EXPECT_TRUE(sent_.empty());
    EXPECT_EQ(std::string(box->GetValue().c_str()), "a\nb");
  }
}

} // namespace
} // namespace pbr

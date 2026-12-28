/*
 * SPDX-FileCopyrightText: 2026 Liam Lee
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 */
#include "testdir.h"
#include <cstddef>
#include <deque>
#include <fcitx-config/rawconfig.h>
#include <fcitx-utils/capabilityflags.h>
#include <fcitx-utils/eventdispatcher.h>
#include <fcitx-utils/key.h>
#include <fcitx-utils/keysym.h>
#include <fcitx-utils/log.h>
#include <fcitx-utils/macros.h>
#include <fcitx-utils/testing.h>
#include <fcitx-utils/utf8.h>
#include <fcitx/addonmanager.h>
#include <fcitx/event.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputcontextmanager.h>
#include <fcitx/inputmethodgroup.h>
#include <fcitx/inputmethodmanager.h>
#include <fcitx/inputpanel.h>
#include <fcitx/instance.h>
#include <string>
#include <utility>

using namespace fcitx;

namespace {

const CapabilityFlags direct{CapabilityFlag::Preedit,
                             CapabilityFlag::SurroundingText};

// Applies commit and delete like a real client, and reports its text back
// `lag` keys late.
class TextField : public InputContext {
public:
    TextField(InputContextManager &manager, CapabilityFlags caps,
              size_t lag = 0)
        : InputContext(manager, "textfield"), lag_(lag) {
        created();
        setCapabilityFlags(caps);
        focusIn();
        surroundingText().setText("", 0, 0);
        updateSurroundingText();
    }
    ~TextField() override { destroy(); }
    const char *frontend() const override { return "test"; }

    // '<' is BackSpace, '|' is Return.
    void type(const std::string &keys) {
        for (char c : keys) {
            const Key key = c == '<'   ? Key(FcitxKey_BackSpace)
                            : c == '|' ? Key(FcitxKey_Return)
                                       : Key(static_cast<KeySym>(c));
            KeyEvent event(this, key);
            if (!keyEvent(event)) {
                if (c == '<') {
                    erase(-1, 1);
                } else {
                    insert(c == '|' ? "\n" : std::string(1, c));
                }
            }
            report();
        }
    }
    void click(size_t cursor) {
        cursor_ = cursor;
        pending_.clear();
        reset();
        report();
    }

    std::string text;
    int preedits = 0;

protected:
    void commitStringImpl(const std::string &t) override { insert(t); }
    void deleteSurroundingTextImpl(int offset, unsigned int size) override {
        erase(offset, size);
    }
    void forwardKeyImpl(const ForwardKeyEvent & /*key*/) override {}
    void updatePreeditImpl() override {
        if (!inputPanel().clientPreedit().empty()) {
            preedits++;
        }
    }

private:
    void report() {
        pending_.emplace_back(text, cursor_);
        if (pending_.size() > lag_) {
            auto [t, c] = pending_.front();
            pending_.pop_front();
            surroundingText().setText(t, c, c);
            updateSurroundingText();
        }
    }
    void insert(const std::string &t) {
        text.insert(utf8::ncharByteLength(text.begin(), cursor_), t);
        cursor_ += utf8::length(t);
    }
    void erase(int offset, unsigned int size) {
        const int from = static_cast<int>(cursor_) + offset;
        if (from < 0) {
            return;
        }
        const auto begin = utf8::ncharByteLength(text.begin(), from);
        const auto end = utf8::ncharByteLength(text.begin(), from + size);
        text.erase(begin, end - begin);
        cursor_ = from;
    }

    size_t lag_;
    size_t cursor_ = 0;
    std::deque<std::pair<std::string, size_t>> pending_;
};

void run(Instance *instance) {
    auto group = instance->inputMethodManager().currentGroup();
    group.inputMethodList().clear();
    group.inputMethodList().push_back(InputMethodGroupItem("unikey"));
    group.setDefaultInputMethod("unikey");
    instance->inputMethodManager().setGroup(group);
    auto *unikey = instance->addonManager().addon("unikey", true);
    FCITX_ASSERT(unikey);
    RawConfig config;
    config.setValueByPath("DirectCommit", "True");
    config.setValueByPath("Macro", "False");
    unikey->setConfig(config);
    auto &icm = instance->inputContextManager();

    // Same result as with the preedit, without any preedit.
    for (const std::string keys :
         {"tieengs vieetj|", "nguwowif Vieejt Nam, xin chaof.|",
          "thuowngr thuwowngr|", "tieengs< Vieetj<<n|", "chaof|banj|",
          "chaof< chaof|", "expect windows google|", "aaa ddd ww|"}) {
        TextField reference(icm, CapabilityFlag::Preedit);
        reference.type(keys);
        FCITX_ASSERT(reference.preedits > 0);
        for (size_t lag : {0, 1, 2, 3}) {
            TextField field(icm, direct, lag);
            field.type(keys);
            FCITX_ASSERT(field.text == reference.text)
                << keys << " lag " << lag << ": " << field.text
                << " != " << reference.text;
            FCITX_ASSERT(field.preedits == 0) << keys;
        }
    }
    {
        // The word is in the client already when the focus leaves.
        TextField field(icm, direct);
        field.type("tieengs");
        FCITX_ASSERT(field.text == "tiếng") << field.text;
    }
    {
        TextField field(icm, direct);
        field.type("xin chaof");
        field.click(3);
        field.type("h");
        FCITX_ASSERT(field.text == "xinh chào") << field.text;
    }
    // Everything else keeps the preedit.
    for (const auto caps :
         {CapabilityFlags{CapabilityFlag::Preedit},
          direct | CapabilityFlag::Url, direct | CapabilityFlag::Terminal}) {
        TextField field(icm, caps);
        field.type("tieengs ");
        FCITX_ASSERT(field.text == "tiếng ") << field.text;
        FCITX_ASSERT(field.preedits > 0);
    }
}

} // namespace

int main() {
    setupTestingEnvironmentPath(TESTING_BINARY_DIR, {"bin"},
                                {TESTING_BINARY_DIR "/test"});
    char arg0[] = "testdirectcommit";
    char arg1[] = "--disable=all";
    char arg2[] = "--enable=testim,unikey";
    char *argv[] = {arg0, arg1, arg2};
    Instance instance(FCITX_ARRAY_SIZE(argv), argv);
    instance.addonManager().registerDefaultLoader(nullptr);
    instance.eventDispatcher().schedule([&instance]() {
        run(&instance);
        instance.eventDispatcher().detach();
        instance.exit();
    });
    instance.exec();
    return 0;
}

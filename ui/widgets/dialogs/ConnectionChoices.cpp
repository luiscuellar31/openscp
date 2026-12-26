#include "widgets/dialogs/ConnectionChoices.hpp"

#include "openscp/Protocol.hpp"

#include <QComboBox>
#include <QCoreApplication>
#include <QString>

#include <initializer_list>

namespace openscpui {
namespace {

struct Choice {
    QString text;
    QString explanation;
    int value;
};

void addChoices(QComboBox &combo, std::initializer_list<Choice> choices) {
    for (const Choice &choice : choices) {
        combo.addItem(choice.text, choice.value);
        combo.setItemData(combo.count() - 1, choice.explanation,
                          Qt::ToolTipRole);
    }
    const auto explainChoice = [&combo](int index) {
        combo.setToolTip(combo.itemData(index, Qt::ToolTipRole).toString());
    };
    QObject::connect(&combo, &QComboBox::currentIndexChanged, &combo,
                     explainChoice);
    explainChoice(combo.currentIndex());
}

} // namespace

void addScpModes(QComboBox &combo) {
    using openscp::ScpTransferMode;
    addChoices(
        combo,
        {{QCoreApplication::translate("ConnectionDialog",
                                      "Automatic (safe SFTP uploads)"),
          QCoreApplication::translate(
              "ConnectionDialog", "Uploads go through SFTP: each file takes "
                                  "its place only when it is complete."),
          static_cast<int>(ScpTransferMode::Auto)},
         {QCoreApplication::translate("ConnectionDialog",
                                      "SCP only (less safe uploads)"),
          QCoreApplication::translate(
              "ConnectionDialog",
              "Uploads write over the file on the server without asking. One "
              "that is canceled or fails can leave it incomplete."),
          static_cast<int>(ScpTransferMode::ScpOnly)}});
}

void addServerChecks(QComboBox &combo) {
    using openscp::KnownHostsPolicy;
    addChoices(
        combo,
        {{QCoreApplication::translate("ConnectionDialog",
                                      "Only known servers (strict)"),
          QCoreApplication::translate("ConnectionDialog",
                                      "A server whose key is not in the "
                                      "known_hosts file yet is refused."),
          static_cast<int>(KnownHostsPolicy::Strict)},
         {QCoreApplication::translate("ConnectionDialog", "Ask the first time"),
          QCoreApplication::translate(
              "ConnectionDialog",
              "If you accept the key of a new server, it is saved in "
              "known_hosts. If that key changes later, the connection is "
              "refused (TOFU)."),
          static_cast<int>(KnownHostsPolicy::AcceptNew)},
         {QCoreApplication::translate("ConnectionDialog",
                                      "Do not check (not recommended)"),
          QCoreApplication::translate(
              "ConnectionDialog",
              "Someone could pose as the server. OpenSCP warns you before it "
              "connects, and again after the time chosen in Settings."),
          static_cast<int>(KnownHostsPolicy::Off)}});
}

void addCopyChecks(QComboBox &combo) {
    using openscp::TransferIntegrityPolicy;
    addChoices(
        combo,
        {{QCoreApplication::translate("ConnectionDialog",
                                      "When possible (recommended)"),
          QCoreApplication::translate(
              "ConnectionDialog",
              "Makes sure that the original did not change meanwhile, and "
              "compares the whole file (SHA-256) when a transfer is resumed."),
          static_cast<int>(TransferIntegrityPolicy::Optional)},
         {QCoreApplication::translate("ConnectionDialog",
                                      "Always (fails if it cannot be done)"),
          QCoreApplication::translate(
              "ConnectionDialog",
              "Compares every copy with the original (SHA-256). It takes "
              "longer."),
          static_cast<int>(TransferIntegrityPolicy::Required)},
         {QCoreApplication::translate("ConnectionDialog",
                                      "Never (not recommended)"),
          QCoreApplication::translate(
              "ConnectionDialog",
              "A copy that was damaged on the way is not noticed."),
          static_cast<int>(TransferIntegrityPolicy::Off)}});
}

} // namespace openscpui

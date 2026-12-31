#pragma once

#include "logic/updates/UpdateMetadata.hpp"

#include <QNetworkAccessManager>
#include <QPointer>
#include <QTemporaryFile>
#include <QThreadPool>

#include <functional>
#include <memory>

class QNetworkReply;

namespace openscpui {
class UpdateController : public QObject {
    Q_OBJECT
    public:
    // An injected manager is borrowed and must outlive this controller.
    explicit UpdateController(QObject *parent = nullptr,
                              QNetworkAccessManager *network = nullptr);
    // For tests, which no package runs and which sign with their own key.
    UpdateController(QObject *parent, QNetworkAccessManager *network,
                     UpdateInstallation installation,
                     const QByteArray &publicKey);
    ~UpdateController() override;
    void check(bool manual);
    void install(const UpdateArtifact &artifact);
    void cancel();
    void setCanInstall(std::function<bool()> canInstall) {
        canInstall_ = std::move(canInstall);
    }
    bool busy() const { return busy_; }
    bool installing() const { return installing_; }
    UpdateInstallation installation() const { return installation_; }
    // Which installation a Windows setup updates, if this is one.
    std::optional<WindowsSetupScope> setupScope() const {
        return windowsSetupScope_;
    }

    signals:
    void available(const openscpui::UpdateRelease &release);
    void checked(bool manual, const QString &error);
    void progress(qint64 received, qint64 total);
    void installed(bool success, const QString &error);

    private:
    QNetworkReply *get(const QUrl &url);
    void request(
        const QUrl &url, qint64 limit,
        std::function<void(const QByteArray &, const QString &)> completion);
    void finishCheck(bool manual, const UpdateRelease &release);
    std::optional<UpdateArtifact> verifyManifest(const QByteArray &manifest,
                                                 const QByteArray &signature,
                                                 const QString &version,
                                                 QString &error) const;
    void publishDownloaded(const UpdateArtifact &artifact);
    void finishInstall(bool success, const QString &error);

    QNetworkAccessManager *network_;
    QThreadPool worker_;
    QPointer<QNetworkReply> reply_;
    std::unique_ptr<QTemporaryFile> download_;
    std::optional<WindowsSetupScope> windowsSetupScope_;
    UpdateInstallation installation_;
    QByteArray publicKey_;
    std::optional<UpdateArtifact> verifiedArtifact_;
    std::function<bool()> canInstall_;
    bool busy_ = false;
    bool installing_ = false;
    bool restartRequired_ = false;
};
} // namespace openscpui

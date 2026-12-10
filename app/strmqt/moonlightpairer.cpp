#include "moonlightpairer.h"
#include "computerstore.h"
#include "core/certpin.h"

#include "backend/nvhttp.h"
#include "backend/nvpairingmanager.h"

#include <QtDebug>

using StrmQt::CertPin::fingerprint;

std::shared_ptr<NvComputer> MoonlightPairer::pairedComputer()
{
    std::lock_guard<std::mutex> lock(m_Mutex);
    return m_Paired;
}

MoonlightPairer::Outcome MoonlightPairer::pair(const QString& host, int port, const QString& pin)
{
    try {
        // serverinfo over HTTP first, as adding a host does: the certificate
        // is not known yet.
        NvHTTP http(NvAddress(host, quint16(port)), 0, QSslCertificate(), true);
        QString serverInfo = http.getServerInfo(NvHTTP::NVLL_VERBOSE, false);
        auto computer = std::make_shared<NvComputer>(http, serverInfo);
        computer->manualAddress = NvAddress(host, quint16(port));

        // Paired before (the same Sunshine, stored): the certificate is the one pinned then.
        std::shared_ptr<NvComputer> stored = ComputerStore::load();
        if (stored && stored->uuid == computer->uuid && !stored->serverCert.isNull()) {
            NvHTTP https(NvAddress(host, quint16(port)), computer->activeHttpsPort, stored->serverCert, true);
            QString pinnedInfo = https.getServerInfo(NvHTTP::NVLL_VERBOSE, false);
            NvComputer pinned(https, pinnedInfo);
            if (pinned.pairState == NvComputer::PS_PAIRED) {
                computer->serverCert = stored->serverCert;
                computer->pairState = NvComputer::PS_PAIRED;
                computer->macAddress = pinned.macAddress.isEmpty() ? stored->macAddress : pinned.macAddress;
                {
                    std::lock_guard<std::mutex> lock(m_Mutex);
                    m_Paired = computer;
                }
                Outcome outcome;
                outcome.result = Result::AlreadyPaired;
                outcome.uuid = computer->uuid;
                outcome.name = computer->name;
                outcome.certFingerprint = fingerprint(stored->serverCert);
                return outcome;
            }
        }

        if (computer->pairState == NvComputer::PS_PAIRED) {
            // Sunshine says paired, but no certificate is pinned here to stream with.
            qWarning() << "StrmQt stream pairing: Sunshine reports this client paired; pairing again";
        }

        NvPairingManager pairing(computer.get());
        QSslCertificate serverCert;
        // Waits on the host until the PIN is entered there.
        NvPairingManager::PairState state = pairing.pair(computer->appVersion, pin, serverCert);
        switch (state) {
        case NvPairingManager::PAIRED: {
            computer->serverCert = serverCert;
            computer->pairState = NvComputer::PS_PAIRED;
            {
                std::lock_guard<std::mutex> lock(m_Mutex);
                m_Paired = computer;
            }
            Outcome outcome;
            outcome.result = Result::Paired;
            outcome.uuid = computer->uuid;
            outcome.name = computer->name;
            outcome.certFingerprint = fingerprint(serverCert);
            return outcome;
        }
        case NvPairingManager::PIN_WRONG:
            return Outcome::of(Result::WrongPin);
        case NvPairingManager::ALREADY_IN_PROGRESS:
            return Outcome::of(Result::SessionPending);
        case NvPairingManager::FAILED:
        default:
            return Outcome::of(Result::Refused, computer->currentGameId != 0 ? QStringLiteral("busy streaming") : QString());
        }
    }
    catch (const GfeHttpResponseException& e) {
        qWarning() << "StrmQt stream pairing:" << e.toQString();
        if (e.getStatusCode() == 409) {
            // "A pairing session with this uniqueid already exists"
            return Outcome::of(Result::SessionPending, e.toQString());
        }
        return Outcome::of(Result::Refused, e.toQString());
    }
    catch (const QtNetworkReplyException& e) {
        qWarning() << "StrmQt stream pairing:" << e.toQString();
        return Outcome::of(Result::Unreachable, e.toQString());
    }
    catch (const std::exception& e) {
        qWarning() << "StrmQt stream pairing:" << e.what();
        return Outcome::of(Result::Refused, QString::fromUtf8(e.what()));
    }
}

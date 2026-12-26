#include "SmbComms.h"
#include <WiFi.h>
#include <Preferences.h>
#include "esp_wifi.h"

#define NVS_SMB_NS "smb"

SmbComms* SmbComms::_instance = nullptr;

// ============================================================
SmbComms::SmbComms() {
    _instance = this;
}

// ============================================================
void SmbComms::begin() {
    loadFromNVS();
    startLink();
}

// ESP-NOW runs on the WiFi driver and panics if started without it, so with
// WiFi switched off the link waits until WiFi is turned on.
void SmbComms::startLink() {
    if (_linkUp || WiFi.getMode() == WIFI_OFF || (long)(millis() - _nextLinkTry) < 0) return;
    if (esp_now_init() != ESP_OK) {
        // Try again later, backing off to once a minute.
        _linkTries = min<uint8_t>(_linkTries + 1, 6);
        _nextLinkTry = millis() + (1000UL << _linkTries);
        Serial.println("SMB ESP-NOW: init FAILED");
        return;
    }
    _linkUp = true;
    _linkTries = 0;
    esp_now_register_recv_cb(SmbComms::onReceive);
    esp_now_register_send_cb(SmbComms::onSent);
    Serial.println("SMB ESP-NOW: Initialized");

    if (_hasPairedMac) {
        if (registerPeer(_smbMac)) {
            _peerRegistered = true;
            _state = SmbPairingState::PAIRED;
            Serial.printf("SMB ESP-NOW: Auto-paired (NVS restore) SMB=%02X:%02X:%02X:%02X:%02X:%02X\n",
                          _smbMac[0], _smbMac[1], _smbMac[2],
                          _smbMac[3], _smbMac[4], _smbMac[5]);
            // Push current config immediately so SMB gets setpoint/invert after reboot
            sendConfig(_setpoint, _invert);
        } else {
            Serial.println("SMB ESP-NOW: Peer registration failed — idle (pair again via web UI)");
        }
    } else {
        Serial.println("SMB ESP-NOW: No stored pairing — use web UI to pair");
    }
}

void SmbComms::linkDown() {
    if (!_linkUp) return;
    sendRelayOff();
    delay(20);  // let the packet leave before the radio stops
    esp_now_unregister_recv_cb();
    esp_now_unregister_send_cb();
    esp_now_deinit();
    _linkUp = false;
    _peerRegistered = false;
    if (_state != SmbPairingState::IDLE) _state = SmbPairingState::IDLE;
    _offWanted = false;
}

void SmbComms::requestPairing() {
    Hold h(_lock);
    _wantPair = true;
}

void SmbComms::requestUnpair() {
    Hold h(_lock);
    _wantUnpair = true;
}

void SmbComms::requestConfig(float setpoint, bool invert) {
    Hold h(_lock);
    _wantConfig = true;
    _wantSetpoint = setpoint;
    _wantInvert = invert;
}

uint8_t SmbComms::relayOffStatus() const { return _offStatus; }

uint32_t SmbComms::sendFailures() const {
    Hold h(_lock);
    return _failures;
}

void SmbComms::onSent(const uint8_t*, esp_now_send_status_t status) {
    if (!_instance) return;
    Hold h(_instance->_lock);
    _instance->_sendDone = true;
    _instance->_lastSendOk = status == ESP_NOW_SEND_SUCCESS;
    if (!_instance->_lastSendOk) _instance->_failures++;
}

// ============================================================
void SmbComms::update() {
    if (!_linkUp) startLink();

    Rx rx[4];
    uint8_t n;
    bool pair, unpairNow, config, sent, ok;
    float sp;
    bool inv;
    {
        Hold h(_lock);
        n = _rxCount;
        memcpy(rx, _rx, sizeof rx);
        _rxCount = 0;
        pair = _wantPair;
        unpairNow = _wantUnpair;
        config = _wantConfig;
        sp = _wantSetpoint;
        inv = _wantInvert;
        _wantPair = _wantUnpair = _wantConfig = false;
        sent = _sendDone;
        ok = _lastSendOk;
        _sendDone = false;
    }
    for (int i = 0; i < n; i++) handleRecv(rx[i].mac, rx[i].data, rx[i].len);
    if (unpairNow) unpair();
    if (pair) startPairing();
    if (config) {
        _setpoint = sp;
        _invert = inv;
        saveToNVS();
        sendConfig(_setpoint, _invert);
    }

    if (_offWanted) {
        if (sent && ok && millis() - _offSentAt < 200) {
            _offWanted = false;
            _offStatus = 2;
        } else if (millis() - _offSentAt >= 150) {
            if (_offTries >= 10) {
                _offWanted = false;
                _offStatus = 3;
                Serial.println("SMB ESP-NOW: RELAY_OFF not acknowledged");
            } else {
                transmitOff();
            }
        }
    }
    if (_state != SmbPairingState::BROADCASTING) return;

    unsigned long now = millis();

    // Abort after timeout
    if (now - _pairingStartTime >= PAIRING_TIMEOUT_MS) {
        Serial.println("SMB ESP-NOW: Pairing broadcast timed out");
        _state = SmbPairingState::IDLE;
        return;
    }

    // Send a beacon every 500ms
    if (now - _lastBeaconTime >= BEACON_INTERVAL_MS) {
        PktPairingBeacon pkt;
        pkt.type    = PKT_PAIRING_BEACON;
        pkt.channel = getCurrentChannel();
        WiFi.macAddress(pkt.mac);

        // Broadcast address
        const uint8_t broadcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
        // Ensure broadcast peer exists
        if (!esp_now_is_peer_exist(broadcast)) {
            esp_now_peer_info_t peer = {};
            memcpy(peer.peer_addr, broadcast, 6);
            peer.channel = 0;
            peer.ifidx   = WIFI_IF_STA;  // WMB runs in STA mode
            peer.encrypt = false;
            esp_now_add_peer(&peer);
        }
        esp_now_send(broadcast, reinterpret_cast<const uint8_t*>(&pkt), sizeof(pkt));
        _lastBeaconTime = now;
    }
}

// ============================================================
void SmbComms::startPairing() {
    sendRelayOff();
    // Remove any existing peer before starting a new pairing
    if (_hasPairedMac && _peerRegistered) {
        removePeer(_smbMac);
        _peerRegistered = false;
    }
    _hasPairedMac = false;

    _state            = SmbPairingState::BROADCASTING;
    _pairingStartTime = millis();
    _lastBeaconTime   = 0;
    Serial.printf("SMB ESP-NOW: Pairing broadcast started (%lus window, %lums interval)\n",
                  PAIRING_TIMEOUT_MS / 1000, BEACON_INTERVAL_MS);
}

// ============================================================
void SmbComms::unpair() {
    Serial.println("SMB ESP-NOW: Unpairing");
    sendRelayOff();
    if (_peerRegistered) {
        removePeer(_smbMac);
        _peerRegistered = false;
    }
    _hasPairedMac = false;
    memset(_smbMac, 0, 6);
    _state = SmbPairingState::IDLE;

    Preferences prefs;
    if (prefs.begin(NVS_SMB_NS, false)) {
        prefs.putBool("paired", false);
        prefs.end();
    }
}

// ============================================================
void SmbComms::sendRelayOn() {
    if (!_peerRegistered || _state != SmbPairingState::PAIRED) return;
    _offWanted = false;
    PktRelayCmd pkt;
    pkt.type = PKT_RELAY_ON;
    esp_err_t err = esp_now_send(_smbMac, reinterpret_cast<const uint8_t*>(&pkt), sizeof(pkt));
    Serial.printf("SMB ESP-NOW: RELAY_ON %s\n", err == ESP_OK ? "sent" : "send failed");
}

void SmbComms::sendRelayOff() {
    if (!_peerRegistered || _state != SmbPairingState::PAIRED) return;
    _offWanted = true;
    _offTries = 0;
    transmitOff();
}

void SmbComms::transmitOff() {
    PktRelayCmd pkt;
    pkt.type = PKT_RELAY_OFF;
    {
        Hold h(_lock);
        _sendDone = false;
    }
    esp_err_t err = esp_now_send(_smbMac, reinterpret_cast<const uint8_t*>(&pkt), sizeof(pkt));
    _offSentAt = millis();
    _offTries++;
    _offStatus = 1;
    if (err != ESP_OK) {
        Hold h(_lock);
        _failures++;
    }
    if (_offTries == 1) Serial.printf("SMB ESP-NOW: RELAY_OFF %s\n", err == ESP_OK ? "sent" : "send failed");
}

// ============================================================
void SmbComms::sendWeightUpdate(float weight) {
    if (!_peerRegistered || _state != SmbPairingState::PAIRED || _offWanted) return;
    PktWeightUpdate pkt;
    pkt.type   = PKT_WEIGHT_UPDATE;
    pkt.weight = weight;
    esp_now_send(_smbMac, reinterpret_cast<const uint8_t*>(&pkt), sizeof(pkt));
}

// ============================================================
void SmbComms::sendConfig(float setpoint, bool invert) {
    if (!_peerRegistered || _state != SmbPairingState::PAIRED) return;
    PktConfigUpdate pkt;
    pkt.type     = PKT_CONFIG_UPDATE;
    pkt.setpoint = setpoint;
    pkt.invert   = invert ? 1 : 0;
    pkt.channel  = getCurrentChannel();
    esp_now_send(_smbMac, reinterpret_cast<const uint8_t*>(&pkt), sizeof(pkt));
    Serial.printf("SMB ESP-NOW: CONFIG_UPDATE sent (setpoint=%.1fg, invert=%d)\n",
                  setpoint, invert ? 1 : 0);
}

// ============================================================
void SmbComms::setSetpoint(float grams) {
    _setpoint = grams;
    saveToNVS();
    sendConfig(_setpoint, _invert);
}

void SmbComms::setInvert(bool invert) {
    _invert = invert;
    saveToNVS();
    sendConfig(_setpoint, _invert);
}

// ============================================================
// Static ESP-NOW receive callback (WiFi driver task)
// ============================================================
void SmbComms::onReceive(const uint8_t* mac, const uint8_t* data, int len) {
    if (!_instance || len < 1 || len > 32) return;
    Hold h(_instance->_lock);
    if (_instance->_rxCount >= 4) return;
    Rx& r = _instance->_rx[_instance->_rxCount++];
    memcpy(r.mac, mac, 6);
    memcpy(r.data, data, len);
    r.len = (uint8_t)len;
}

void SmbComms::handleRecv(const uint8_t* mac, const uint8_t* data, int len) {
    if (len < 1) return;
    const uint8_t pktType = data[0];

    switch (pktType) {

    // ----------------------------------------------------------
    case PKT_PAIRING_RESPONSE: {
        if (_state != SmbPairingState::BROADCASTING) break;
        if (len < static_cast<int>(sizeof(PktPairingResponse))) break;

        Serial.printf("SMB ESP-NOW: PAIRING_RESPONSE from %02X:%02X:%02X:%02X:%02X:%02X\n",
                      mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

        // Register SMB as peer so we can send the CONFIRM
        if (!esp_now_is_peer_exist(mac)) {
            registerPeer(mac);
        }

        // Send PAIRING_CONFIRM
        PktPairingConfirm confirm;
        confirm.type    = PKT_PAIRING_CONFIRM;
        confirm.channel = getCurrentChannel();
        WiFi.macAddress(confirm.mac);

        esp_err_t err = esp_now_send(mac,
                                     reinterpret_cast<const uint8_t*>(&confirm),
                                     sizeof(confirm));
        if (err == ESP_OK) {
            memcpy(_smbMac, mac, 6);
            _hasPairedMac   = true;
            _peerRegistered = true;
            _state          = SmbPairingState::PAIRED;
            saveToNVS();
            Serial.printf("SMB ESP-NOW: PAIRED! SMB=%02X:%02X:%02X:%02X:%02X:%02X\n",
                          mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        } else {
            Serial.printf("SMB ESP-NOW: PAIRING_CONFIRM send error: %s\n",
                          esp_err_to_name(err));
            removePeer(mac);
        }
        break;
    }

    // ----------------------------------------------------------
    case PKT_STATUS_ACK: {
        if (_state != SmbPairingState::PAIRED) break;
        if (len < static_cast<int>(sizeof(PktStatusAck))) break;

        const auto* pkt = reinterpret_cast<const PktStatusAck*>(data);
        _smbRelayOn       = pkt->relayOn != 0;
        _smbLastWeight    = pkt->lastWeight;
        _lastStatusAckTime = millis();
        break;
    }

    default:
        break;
    }
}

// ============================================================
// Peer helpers
// ============================================================
bool SmbComms::registerPeer(const uint8_t* mac) {
    esp_now_peer_info_t peer = {};
    memcpy(peer.peer_addr, mac, 6);
    peer.channel = 0;
    peer.ifidx   = WIFI_IF_STA;  // WMB runs in STA mode
    peer.encrypt = false;
    esp_err_t err = esp_now_add_peer(&peer);
    if (err != ESP_OK && err != ESP_ERR_ESPNOW_EXIST) {
        Serial.printf("SMB ESP-NOW: esp_now_add_peer failed: %s\n", esp_err_to_name(err));
        return false;
    }
    return true;
}

void SmbComms::removePeer(const uint8_t* mac) {
    if (esp_now_is_peer_exist(mac)) {
        esp_now_del_peer(mac);
    }
}

uint8_t SmbComms::getCurrentChannel() const {
    uint8_t ch = 0;
    wifi_second_chan_t sec = WIFI_SECOND_CHAN_NONE;
    esp_wifi_get_channel(&ch, &sec);
    return ch;
}

// ============================================================
// NVS
// ============================================================
void SmbComms::loadFromNVS() {
    Preferences prefs;
    if (prefs.begin(NVS_SMB_NS, /*readOnly=*/true)) {
        _hasPairedMac = prefs.getBool("paired", false);
        if (_hasPairedMac) {
            size_t n = prefs.getBytes("smb_mac", _smbMac, 6);
            if (n != 6) _hasPairedMac = false;
        }
        _setpoint = prefs.getFloat("setpoint", 36.0f);
        if (!(_setpoint > 0 && _setpoint < 2000)) _setpoint = 36.0f;
        _invert   = prefs.getBool ("invert",   false);
        prefs.end();
    }
}

void SmbComms::saveToNVS() {
    Preferences prefs;
    if (prefs.begin(NVS_SMB_NS, /*readOnly=*/false)) {
        prefs.putBool ("paired",   _hasPairedMac);
        if (_hasPairedMac) {
            prefs.putBytes("smb_mac", _smbMac, 6);
        }
        prefs.putFloat("setpoint", _setpoint);
        prefs.putBool ("invert",   _invert);
        prefs.end();
    }
}

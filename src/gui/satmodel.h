#pragma once

#include <QObject>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

#include <vector>

#include "hurusat_dsp.h"
#include "hurusat_shared.h"

class SatEngine;
class QProcess;

// The window's model: the preset (bands, crossovers, global settings), undo,
// presets as .sat files, and the bridge to the audio thread / shared file.
class SatModel : public QObject
{
    Q_OBJECT
    Q_PROPERTY(int bandCount READ bandCount NOTIFY paramsChanged)
    Q_PROPERTY(int maxBands READ maxBands CONSTANT)
    Q_PROPERTY(int selected READ selected WRITE setSelected NOTIFY selectedChanged)
    Q_PROPERTY(QVariantMap selectedBand READ selectedBand NOTIFY paramsChanged)
    Q_PROPERTY(QVariantList bands READ bands NOTIFY paramsChanged)
    Q_PROPERTY(QVariantList cross READ cross NOTIFY paramsChanged)
    Q_PROPERTY(QStringList styleNames READ styleNames CONSTANT)
    Q_PROPERTY(int oversample READ oversample NOTIFY paramsChanged)
    Q_PROPERTY(double outputDb READ outputDb NOTIFY paramsChanged)
    Q_PROPERTY(int solo READ solo NOTIFY paramsChanged)
    Q_PROPERTY(QStringList presets READ presets NOTIFY presetsChanged)
    Q_PROPERTY(QString loadedPreset READ loadedPreset NOTIFY paramsChanged)
    Q_PROPERTY(bool canUndo READ canUndo NOTIFY historyChanged)
    Q_PROPERTY(bool canRedo READ canRedo NOTIFY historyChanged)
    Q_PROPERTY(bool playing READ playing NOTIFY playingChanged)
    Q_PROPERTY(bool engineRunning READ engineRunning NOTIFY spectrumChanged)
    Q_PROPERTY(QString sourceLabel READ sourceLabel NOTIFY sourceChanged)
    Q_PROPERTY(QString sourceFile READ sourceFile NOTIFY sourceChanged)
    Q_PROPERTY(double levelIn READ levelIn NOTIFY spectrumChanged)
    Q_PROPERTY(double levelOut READ levelOut NOTIFY spectrumChanged)
    Q_PROPERTY(QVariantList spectrumIn READ spectrumIn NOTIFY spectrumChanged)
    Q_PROPERTY(QVariantList spectrumOut READ spectrumOut NOTIFY spectrumChanged)
    Q_PROPERTY(QString sharedPath READ sharedPath CONSTANT)
    Q_PROPERTY(QString status READ status WRITE setStatus NOTIFY statusChanged)
    Q_PROPERTY(bool chainOn READ chainOn NOTIFY chainChanged)
    Q_PROPERTY(bool chainBusy READ chainBusy NOTIFY chainChanged)

public:
    explicit SatModel(QObject *parent = nullptr);
    ~SatModel() override;

    int bandCount() const { return m_p.bands; }
    int maxBands() const { return HS_MAX_BANDS; }
    int selected() const { return m_selected; }
    Q_INVOKABLE void setSelected(int index);
    QVariantMap selectedBand() const;
    QVariantList bands() const;
    QVariantList cross() const;
    QStringList styleNames() const;
    int oversample() const { return m_p.oversample; }
    double outputDb() const { return m_p.output_db; }
    int solo() const { return m_p.solo; }
    QStringList presets() const;
    QString loadedPreset() const { return m_loadedPreset; }
    bool canUndo() const { return !m_undo.empty(); }
    bool canRedo() const { return !m_redo.empty(); }
    bool playing() const { return m_playing; }
    bool engineRunning() const { return m_running; }
    bool chainOn() const { return m_chainOn; }
    bool chainBusy() const { return m_chainBusy; }
    QString sourceLabel() const;
    QString sourceFile() const;
    double levelIn() const { return m_levelIn; }
    double levelOut() const { return m_levelOut; }
    QVariantList spectrumIn() const { return m_specIn; }
    QVariantList spectrumOut() const { return m_specOut; }
    QString sharedPath() const { return m_sharedPath; }
    QString status() const { return m_status; }
    void setStatus(const QString &s);

    // Tests / CLI access to the raw preset.
    HsPreset rawPreset() const { return m_p; }
    void setRawPreset(const HsPreset &p, const QString &name = QString());
    HsShared *shared() const { return m_sh; }

    // ---- mutation from QML ----
    Q_INVOKABLE void addBand();
    Q_INVOKABLE void removeBand(int index);
    Q_INVOKABLE void setBandValue(int index, const QString &key, double value);
    Q_INVOKABLE void setStyle(int index, int style);
    Q_INVOKABLE void setCross(int index, double hz);
    Q_INVOKABLE void toggleSolo(int index);
    Q_INVOKABLE void setOversample(int os);
    Q_INVOKABLE void setOutput(double db);
    Q_INVOKABLE void beginEdit();
    Q_INVOKABLE void endEdit();
    Q_INVOKABLE void undo();
    Q_INVOKABLE void redo();
    Q_INVOKABLE void loadPreset(const QString &name);
    Q_INVOKABLE void savePreset(const QString &name);
    Q_INVOKABLE void reloadPresets();
    Q_INVOKABLE void play();
    Q_INVOKABLE void stop();
    Q_INVOKABLE void togglePlay();
    Q_INVOKABLE void toggleChain();
    Q_INVOKABLE void setSourceFile(const QString &path);
    Q_INVOKABLE void demoSeed();
    Q_INVOKABLE QString descriptor(int style) const;
    Q_INVOKABLE double binFreq(int b) const { return hs_bin_freq(b); }

signals:
    void paramsChanged();
    void selectedChanged();
    void presetsChanged();
    void historyChanged();
    void playingChanged();
    void sourceChanged();
    void spectrumChanged();
    void statusChanged();
    void chainChanged();
    void requestShot();

private slots:
    void poll();
    void refreshChain();

private:
    void commit(bool history = true);
    void writeShared();
    void snap();
    QString presetsDir(bool create) const;
    void makeDemoSpectrum();

    HsPreset m_p;
    QString m_loadedPreset;
    int m_selected = 0;
    std::vector<HsPreset> m_undo, m_redo;
    bool m_editing = false;
    HsPreset m_editBase;

    HsShared *m_sh = nullptr;
    QString m_sharedPath;
    QTimer m_poll;
    bool m_running = false;
    unsigned m_lastPseq = 0;
    unsigned long long m_lastFrames = 0;
    float m_levelIn = -120.0f, m_levelOut = -120.0f;
    QVariantList m_specIn, m_specOut;

    SatEngine *m_engine = nullptr;
    bool m_playing = false;
    QString m_source;
    QString m_status;
    bool m_demo = false;

    // PipeWire chain state (hurusat-ctl status / on / off)
    QProcess *m_ctlProc = nullptr;
    QTimer m_chainPoll;
    bool m_chainOn = false;
    bool m_chainBusy = false;
};

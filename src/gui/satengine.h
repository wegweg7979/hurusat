#pragma once

#include <QProcess>
#include <QString>
#include <QThread>

#include <atomic>

// Audio thread for the standalone window: reads a source (a file decoded by
// ffmpeg, looped, or a generated pink-noise test signal), runs the DSP with the
// parameters from the shared file, and pipes f32 stereo to paplay.
class SatEngine : public QThread
{
    Q_OBJECT
public:
    explicit SatEngine(QObject *parent = nullptr);
    ~SatEngine() override;

    void setSourceFile(const QString &path) { m_source = path; }
    QString sourceFile() const { return m_source; }
    bool sourceIsFile() const { return !m_source.isEmpty(); }
    void stopEngine();

protected:
    void run() override;

private:
    QString m_source;
    std::atomic<bool> m_stop{false};
};

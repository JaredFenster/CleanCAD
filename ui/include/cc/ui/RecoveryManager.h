#pragma once
#include <QDialog>
#include <nlohmann/json.hpp>
#include <atomic>
#include <filesystem>
#include <thread>
#include <vector>

class QLabel;
class QPushButton;
class QTreeWidget;
namespace cc::ui {
class MainWindow;
class RecoveryManager : public QDialog {
public:
    explicit RecoveryManager(MainWindow* window);
    ~RecoveryManager() override;
    void scan(bool startup);
    bool busy() const { return m_busy; }
    nlohmann::json state() const;
private:
    struct Entry {
        std::filesystem::path journal;
        std::string name, original, error;
        bool assembly = false;
        uintmax_t size = 0;
        std::filesystem::file_time_type time;
    };
    void refresh();
    void act(bool save);
    MainWindow* m_window;
    QTreeWidget* m_list;
    QLabel* m_message;
    QPushButton *m_save, *m_delete, *m_rescan;
    std::vector<Entry> m_entries;
    std::thread m_worker;
    std::atomic<bool> m_stop{false};
    bool m_busy = false, m_scanned = false;
};
}

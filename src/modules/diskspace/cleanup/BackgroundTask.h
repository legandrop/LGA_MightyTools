#ifndef MIGHTYTOOLS_BACKGROUNDTASK_H
#define MIGHTYTOOLS_BACKGROUNDTASK_H

#include "modules/diskspace/cleanup/ScanEngine.h"

#include <atomic>
#include <functional>
#include <memory>
#include <thread>
#include <utility>

// Un calculo de la ventana de limpieza en un hilo propio, con su resultado. Como ScanEngine y CleanupJob:
// no manda senales (la ventana mira finished() con su timer) y nadie espera al hilo. Soltarlo (drop, o
// destruir el objeto) levanta la bandera que recibe la funcion, y el resultado que llegue despues se descarta.
//
// La funcion corre fuera del hilo de la UI: trabaja sobre copias, nunca sobre la ventana.
template <typename Result>
class BackgroundTask
{
public:
    using Function = std::function<Result(const std::atomic<bool> &cancel)>;

    BackgroundTask() = default;
    ~BackgroundTask() { drop(); }
    BackgroundTask(const BackgroundTask &) = delete;
    BackgroundTask &operator=(const BackgroundTask &) = delete;

    void start(Function function)
    {
        drop();
        m_state = std::make_shared<State>();
        try {
            std::thread([state = m_state, function]() {
                const CleanupThreads::Scope scope;
                run(*state, function);
            }).detach();
        } catch (...) {
            // No se pudo crear el hilo (sin recursos): se hace en el acto.
            run(*m_state, function);
        }
    }
    // Hay un calculo en curso, o uno terminado cuyo resultado todavia no se retiro.
    bool isActive() const { return m_state != nullptr; }
    bool isFinished() const { return m_state && m_state->done.load(); }
    // El resultado. Solo con isFinished().
    Result take()
    {
        Result result = std::move(m_state->result);
        m_state.reset();
        return result;
    }
    void drop()
    {
        if (m_state) {
            m_state->cancel.store(true);
            m_state.reset();
        }
    }

private:
    struct State
    {
        std::atomic<bool> cancel{false};
        std::atomic<bool> done{false};
        Result result;
    };

    static void run(State &state, const Function &function)
    {
        try {
            state.result = function(state.cancel);
        } catch (...) {
            state.result = Result(); // sin memoria: el resultado queda vacio
        }
        state.done.store(true);
    }

    std::shared_ptr<State> m_state;
};

#endif // MIGHTYTOOLS_BACKGROUNDTASK_H

#include "templater/auth.h"
#include "templater/config.h"
#include "templater/log.h"
#include "templater/server.h"
#include "templater/signals.h"
#include "templater/tls.h"

#include <unistd.h>

#include <memory>
#include <string>
#include <system_error>

int main() {
    templater::Logger log;
    templater::Config config;
    try {
        config = templater::load_config(environ, templater::main_stack_size());
    } catch (const templater::ConfigError &error) {
        log.error(std::string("configuration: ") + error.what());
        return 1;
    }
    log.log_requests(config.log_requests);
    log.info("starting: templates up to " + std::to_string(config.max_template) + " bytes, data up to " +
             std::to_string(config.max_data) + " bytes, " + std::to_string(config.max_steps) + " steps and " +
             std::to_string(config.render_timeout.count()) + " ms per render, cache of " +
             std::to_string(config.cache_max_bytes) + " bytes in " + config.cache_directory + ", " +
             (config.tls() ? "TLS" : "plain HTTP") + ", authentication " +
             (config.auth == templater::AuthMode::key           ? "by key"
              : config.auth == templater::AuthMode::client_cert ? "by client certificate"
                                                                : "none"));

    std::unique_ptr<templater::Server> server;
    try {
        server = std::make_unique<templater::Server>(config, log);
    } catch (const std::system_error &error) {
        log.error(std::string("template cache: ") + error.what());
        return 1;
    } catch (const templater::TlsError &error) {
        log.error(std::string("TLS: ") + error.what());
        return 1;
    } catch (const templater::AuthError &error) {
        log.error(std::string("authentication: ") + error.what());
        return 1;
    }
    // Before listening, so that no signal finds the default action.
    try {
        templater::install_shutdown_handlers();
    } catch (const std::system_error &error) {
        log.error(std::string("signal handlers: ") + error.what());
        return 1;
    }
    const bool listening = server->run(
        [&](int port) {
        if (port != 0) {
            log.info("listening on " + templater::endpoint(config.address, port));
        } else {
            log.error("failed to listen on " + templater::endpoint(config.address, config.port));
        }
        },
        templater::shutdown_requests);
    if (!listening) return 1;
    log.info("stopped");
    // A second signal cuts the shutdown short.
    return templater::shutdown_requests() >= 2 ? 1 : 0;
}

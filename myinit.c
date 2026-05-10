#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <getopt.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <time.h>
#include <stdarg.h>

#define MAX_LINE 1024
#define MAX_ARGS 64
#define LOGFILE "/tmp/myinit.log"
#define PIDFILE "/tmp/myinit.pid"

static volatile sig_atomic_t got_sighup = 0;
static volatile sig_atomic_t got_sigchld = 0;

static FILE *logfile = NULL;

struct config_line {
    char *path;
    char **args;
    char *stdin_path;
    char *stdout_path;
};

static struct config_line *config = NULL;
static int config_count = 0;

static pid_t *pids = NULL;
static int *pid_to_cfg = NULL;
static int num_children = 0;

static void log_msg(const char *fmt, ...) {
    if (!logfile) return;
    time_t now = time(NULL);
    struct tm *t = localtime(&now);
    char timebuf[32];
    strftime(timebuf, sizeof(timebuf), "%Y-%m-%d %H:%M:%S", t);
    fprintf(logfile, "[%s] ", timebuf);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(logfile, fmt, ap);
    va_end(ap);
    fprintf(logfile, "\n");
    fflush(logfile);
}

static void sig_hup_handler(int sig) {
    (void)sig;
    got_sighup = 1;
}

static void sig_chld_handler(int sig) {
    (void)sig;
    got_sigchld = 1;
}

static void die(const char *msg) {
    fprintf(stderr, "ERROR: %s: %s\n", msg, strerror(errno));
    exit(EXIT_FAILURE);
}

static void daemonize(void) {
    pid_t pid = fork();
    if (pid < 0) die("fork");
    if (pid > 0) _exit(0);
    if (setsid() < 0) die("setsid");
    pid = fork();
    if (pid < 0) die("second fork");
    if (pid > 0) _exit(0);
    if (chdir("/") < 0) die("chdir /");
    umask(0);
    close(STDIN_FILENO);
    close(STDOUT_FILENO);
    close(STDERR_FILENO);
    int fd = open("/dev/null", O_RDWR);
    if (fd < 0) die("open /dev/null");
    dup2(fd, STDOUT_FILENO);
    dup2(fd, STDERR_FILENO);
    if (fd > STDERR_FILENO) close(fd);
}

static int is_absolute(const char *path) {
    return path && path[0] == '/';
}

static int load_config(const char *filename) {
    FILE *f = fopen(filename, "r");
    if (!f) {
        log_msg("Failed to open config file %s: %s", filename, strerror(errno));
        return -1;
    }

    if (config) {
        for (int i = 0; i < config_count; i++) {
            free(config[i].path);
            for (char **a = config[i].args; *a; a++) free(*a);
            free(config[i].args);
            free(config[i].stdin_path);
            free(config[i].stdout_path);
        }
        free(config);
        config = NULL;
        config_count = 0;
    }

    char line[MAX_LINE];
    int line_num = 0;
    while (fgets(line, sizeof(line), f)) {
        line_num++;
        line[strcspn(line, "\n")] = 0;
        if (line[0] == '\0' || line[0] == '#') continue;

        char *path = strtok(line, " \t");
        if (!path) continue;
        if (!is_absolute(path)) {
            log_msg("Config line %d: path '%s' is not absolute", line_num, path);
            fclose(f);
            return -1;
        }

        char *args[MAX_ARGS];
        int argc = 0;
        args[argc++] = path;
        char *arg;
        while ((arg = strtok(NULL, " \t")) && argc < MAX_ARGS - 1) {
            args[argc++] = arg;
        }
        args[argc] = NULL;

        if (argc < 3) {
            log_msg("Config line %d: need at least path, stdin, stdout", line_num);
            fclose(f);
            return -1;
        }

        char *stdin_path = args[argc - 2];
        char *stdout_path = args[argc - 1];
        if (!is_absolute(stdin_path) || !is_absolute(stdout_path)) {
            log_msg("Config line %d: stdin/stdout paths must be absolute", line_num);
            fclose(f);
            return -1;
        }
        args[argc - 2] = NULL;

        struct config_line *tmp = realloc(config, (config_count + 1) * sizeof(*config));
        if (!tmp) {
            log_msg("realloc failed");
            fclose(f);
            return -1;
        }
        config = tmp;
        config[config_count].path = strdup(path);
        config[config_count].args = malloc((argc) * sizeof(char *));
        for (int i = 0; i < argc - 2; i++) {
            config[config_count].args[i] = strdup(args[i]);
        }
        config[config_count].args[argc - 2] = NULL;
        config[config_count].stdin_path = strdup(stdin_path);
        config[config_count].stdout_path = strdup(stdout_path);
        config_count++;
    }
    fclose(f);
    log_msg("Loaded %d config lines", config_count);
    return 0;
}

static void kill_all_children(void) {
    for (int i = 0; i < num_children; i++) {
        if (pids[i] > 0) {
            kill(pids[i], SIGTERM);
        }
    }
    for (int i = 0; i < num_children; i++) {
        if (pids[i] > 0) {
            int status;
            waitpid(pids[i], &status, 0);
        }
    }
    free(pids); pids = NULL;
    free(pid_to_cfg); pid_to_cfg = NULL;
    num_children = 0;
}

static void spawn_process(int cfg_idx) {
    pid_t pid = fork();
    if (pid < 0) {
        log_msg("Fork failed: %s", strerror(errno));
        return;
    }
    if (pid == 0) {
        int in_fd = open(config[cfg_idx].stdin_path, O_RDONLY);
        if (in_fd < 0) {
            fprintf(stderr, "child: cannot open stdin %s\n", config[cfg_idx].stdin_path);
            _exit(1);
        }
        int out_fd = open(config[cfg_idx].stdout_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (out_fd < 0) {
            fprintf(stderr, "child: cannot open stdout %s\n", config[cfg_idx].stdout_path);
            _exit(1);
        }
        dup2(in_fd, STDIN_FILENO);
        dup2(out_fd, STDOUT_FILENO);
        close(in_fd);
        close(out_fd);

        execv(config[cfg_idx].path, config[cfg_idx].args);
        fprintf(stderr, "child: exec %s failed: %s\n", config[cfg_idx].path, strerror(errno));
        _exit(1);
    }

    pids = realloc(pids, (num_children + 1) * sizeof(pid_t));
    pid_to_cfg = realloc(pid_to_cfg, (num_children + 1) * sizeof(int));
    pids[num_children] = pid;
    pid_to_cfg[num_children] = cfg_idx;
    num_children++;
    log_msg("Spawned process %d (%s) with PID %d", cfg_idx, config[cfg_idx].path, pid);
}

static void handle_sigchld(void) {
    int status;
    pid_t pid;
    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        int i;
        for (i = 0; i < num_children; i++) {
            if (pids[i] == pid) break;
        }
        if (i == num_children) {
            log_msg("Unknown child %d exited", pid);
            continue;
        }
        int cfg_idx = pid_to_cfg[i];
        char reason[128];
        if (WIFEXITED(status))
            snprintf(reason, sizeof(reason), "exited with code %d", WEXITSTATUS(status));
        else if (WIFSIGNALED(status))
            snprintf(reason, sizeof(reason), "killed by signal %d", WTERMSIG(status));
        else
            snprintf(reason, sizeof(reason), "terminated abnormally");

        log_msg("Child %d (config %d) %s, restarting", pid, cfg_idx, reason);

        memmove(&pids[i], &pids[i+1], (num_children - i - 1) * sizeof(pid_t));
        memmove(&pid_to_cfg[i], &pid_to_cfg[i+1], (num_children - i - 1) * sizeof(int));
        num_children--;

        spawn_process(cfg_idx);
    }
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "Usage: %s <config file>\n", argv[0]);
        exit(EXIT_FAILURE);
    }

    daemonize();

    logfile = fopen(LOGFILE, "a");
    if (!logfile) {
        fprintf(stderr, "Cannot open logfile %s\n", LOGFILE);
        exit(EXIT_FAILURE);
    }
    setvbuf(logfile, NULL, _IONBF, 0);
    log_msg("myinit started, PID %d", getpid());

    FILE *pidf = fopen(PIDFILE, "w");
    if (pidf) {
        fprintf(pidf, "%d\n", getpid());
        fclose(pidf);
    } else {
        log_msg("Cannot write pid file %s", PIDFILE);
    }

    if (load_config(argv[1]) < 0) {
        log_msg("Initial config load failed, exiting");
        exit(EXIT_FAILURE);
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sig_hup_handler;
    sigaction(SIGHUP, &sa, NULL);

    sa.sa_handler = sig_chld_handler;
    sigaction(SIGCHLD, &sa, NULL);

    for (int i = 0; i < config_count; i++) {
        spawn_process(i);
    }

    while (1) {
        if (got_sighup) {
            got_sighup = 0;
            log_msg("Received SIGHUP, reloading config");
            kill_all_children();
            if (load_config(argv[1]) < 0) {
                log_msg("Config reload failed, exiting");
                break;
            }
            for (int i = 0; i < config_count; i++) {
                spawn_process(i);
            }
        }
        if (got_sigchld) {
            got_sigchld = 0;
            handle_sigchld();
        }
        sleep(1);
    }

    log_msg("myinit exiting");
    fclose(logfile);
    return 0;
}

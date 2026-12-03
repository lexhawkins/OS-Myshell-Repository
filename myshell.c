#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <ctype.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>

#define MAX_TOKENS 256
#define MAX_ARGS 128
#define MAX_COMMANDS 32

static pid_t shell_pgid;
static int shell_terminal = STDIN_FILENO;
static int shell_interactive;

/* Reap completed background children without blocking the shell. */
static void sigchld_handler(int signo)
{
    int saved_errno = errno;
    (void)signo;

    while (waitpid(-1, NULL, WNOHANG) > 0)
        ;

    errno = saved_errno;
}

static void restore_child_signals(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_DFL;
    sigemptyset(&sa.sa_mask);

    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGQUIT, &sa, NULL);
    sigaction(SIGTSTP, &sa, NULL);
    sigaction(SIGTTIN, &sa, NULL);
    sigaction(SIGTTOU, &sa, NULL);
    sigaction(SIGCHLD, &sa, NULL);
}

static void initialize_shell(void)
{
    struct sigaction sa;

    shell_interactive = isatty(shell_terminal);

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_IGN;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGQUIT, &sa, NULL);
    sigaction(SIGTSTP, &sa, NULL);
    sigaction(SIGTTIN, &sa, NULL);
    sigaction(SIGTTOU, &sa, NULL);

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sigchld_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART | SA_NOCLDSTOP;
    sigaction(SIGCHLD, &sa, NULL);

    if (!shell_interactive)
        return;

    while (tcgetpgrp(shell_terminal) != (shell_pgid = getpgrp()))
        kill(-shell_pgid, SIGTTIN);

    shell_pgid = getpid();
    if (setpgid(shell_pgid, shell_pgid) < 0 && errno != EACCES && errno != EPERM)
        perror("setpgid");
    if (tcsetpgrp(shell_terminal, shell_pgid) < 0)
        perror("tcsetpgrp");
}

static void display_help(void)
{
    printf("\n========== MYSHELL HELP ==========\n");
    printf("cd [path]       Change current directory\n");
    printf("pwd             Display current directory\n");
    printf("help            Display this help menu\n");
    printf("exit [status]   Exit myshell\n");
    printf("command &       Run command in background\n");
    printf("cmd1 | cmd2     Connect commands with a pipeline\n");
    printf("<, >, >>        Input, output and append redirection\n");
    printf("CTRL+C          Interrupt foreground command\n");
    printf("CTRL+Z          Suspend foreground command\n");
    printf("==================================\n\n");
}

static void execute_builtin(char **args, int *should_exit, int *shell_status)
{
    if (strcmp(args[0], "pwd") == 0) {
        char cwd[4096];
        if (getcwd(cwd, sizeof(cwd)) == NULL)
            perror("pwd");
        else
            printf("%s\n", cwd);
    } else if (strcmp(args[0], "cd") == 0) {
        const char *path = args[1] ? args[1] : getenv("HOME");
        if (path == NULL) {
            fprintf(stderr, "cd: HOME is not set\n");
            return;
        }
        if (args[1] && args[2]) {
            fprintf(stderr, "cd: too many arguments\n");
            return;
        }
        if (chdir(path) < 0)
            perror("cd");
    } else if (strcmp(args[0], "help") == 0) {
        display_help();
    } else if (strcmp(args[0], "exit") == 0) {
        int status = 0;
        if (args[1]) {
            char *endptr;
            errno = 0;
            long value = strtol(args[1], &endptr, 10);
            if (errno || *endptr != '\0' || value < 0 || value > 255 || args[2]) {
                fprintf(stderr, "exit: invalid status\n");
                return;
            }
            status = (int)value;
        }
        *shell_status = status;
        *should_exit = 1;
    }
}

/* Split input into words and shell operators. Supports simple single/double quotes. */
static int tokenize(char *input, char *storage, char **tokens)
{
    char *p = input;
    char *out = storage;
    int count = 0;

    while (*p) {
        while (isspace((unsigned char)*p))
            p++;
        if (!*p)
            break;
        if (count >= MAX_TOKENS)
            return -1;

        if (*p == '<' || *p == '|' || *p == '&') {
            tokens[count++] = (*p == '<') ? "<" : (*p == '|') ? "|" : "&";
            p++;
            continue;
        }
        if (*p == '>') {
            if (p[1] == '>') {
                tokens[count++] = ">>";
                p += 2;
            } else {
                tokens[count++] = ">";
                p++;
            }
            continue;
        }

        tokens[count++] = out;
        while (*p && !isspace((unsigned char)*p) && *p != '<' && *p != '>' && *p != '|' && *p != '&') {
            if (*p == '\'' || *p == '"') {
                char quote = *p++;
                while (*p && *p != quote)
                    *out++ = *p++;
                if (!*p)
                    return -2;
                p++;
            } else {
                *out++ = *p++;
            }
        }
        *out++ = '\0';
    }
    return count;
}

static int is_operator(const char *s)
{
    return strcmp(s, "<") == 0 || strcmp(s, ">") == 0 ||
           strcmp(s, ">>") == 0 || strcmp(s, "|") == 0 || strcmp(s, "&") == 0;
}

static int parse_command(char **tokens, int count, char **args,
                         char **input_file, char **output_file, int *append)
{
    int argc = 0;
    *input_file = NULL;
    *output_file = NULL;
    *append = 0;

    for (int i = 0; i < count; i++) {
        if (strcmp(tokens[i], "<") == 0 || strcmp(tokens[i], ">") == 0 || strcmp(tokens[i], ">>") == 0) {
            int input_redirect = strcmp(tokens[i], "<") == 0;
            int append_redirect = strcmp(tokens[i], ">>") == 0;
            if (i + 1 >= count || is_operator(tokens[i + 1])) {
                fprintf(stderr, "myshell: missing redirection filename\n");
                return -1;
            }
            if (input_redirect) {
                if (*input_file) {
                    fprintf(stderr, "myshell: duplicate input redirection\n");
                    return -1;
                }
                *input_file = tokens[++i];
            } else {
                if (*output_file) {
                    fprintf(stderr, "myshell: duplicate output redirection\n");
                    return -1;
                }
                *output_file = tokens[++i];
                *append = append_redirect;
            }
        } else {
            if (argc >= MAX_ARGS - 1) {
                fprintf(stderr, "myshell: too many arguments\n");
                return -1;
            }
            args[argc++] = tokens[i];
        }
    }
    args[argc] = NULL;
    if (argc == 0) {
        fprintf(stderr, "myshell: missing command\n");
        return -1;
    }
    return argc;
}

static int apply_redirection(const char *input_file, const char *output_file, int append)
{
    int fd;
    if (input_file) {
        fd = open(input_file, O_RDONLY);
        if (fd < 0) {
            perror(input_file);
            return -1;
        }
        if (dup2(fd, STDIN_FILENO) < 0) {
            perror("dup2");
            close(fd);
            return -1;
        }
        close(fd);
    }
    if (output_file) {
        int flags = O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC);
        fd = open(output_file, flags, 0644);
        if (fd < 0) {
            perror(output_file);
            return -1;
        }
        if (dup2(fd, STDOUT_FILENO) < 0) {
            perror("dup2");
            close(fd);
            return -1;
        }
        close(fd);
    }
    return 0;
}

static void launch_pipeline(char **commands[MAX_COMMANDS],
                            char *input_files[MAX_COMMANDS],
                            char *output_files[MAX_COMMANDS],
                            int appends[MAX_COMMANDS],
                            int command_count, int background)
{
    int pipes[MAX_COMMANDS - 1][2];
    pid_t pgid = 0;
    int launched = 0;
    int pipe_count = command_count - 1;

    for (int i = 0; i < pipe_count; i++) {
        if (pipe(pipes[i]) < 0) {
            perror("pipe");
            for (int j = 0; j < i; j++) {
                close(pipes[j][0]);
                close(pipes[j][1]);
            }
            return;
        }
    }

    for (int i = 0; i < command_count; i++) {
        pid_t pid = fork();
        if (pid < 0) {
            perror("fork");
            break;
        }
        if (pid == 0) {
            restore_child_signals();
            if (pgid == 0)
                setpgid(0, 0);
            else
                setpgid(0, pgid);

            if (i > 0 && dup2(pipes[i - 1][0], STDIN_FILENO) < 0) {
                perror("dup2");
                _exit(1);
            }
            if (i < pipe_count && dup2(pipes[i][1], STDOUT_FILENO) < 0) {
                perror("dup2");
                _exit(1);
            }

            /*
             * Background jobs without an explicit input redirection should
             * not compete with the shell for keyboard input. This also
             * applies to the first command in a background pipeline.
             */
            if (background && i == 0 && input_files[i] == NULL) {
                int devnull = open("/dev/null", O_RDONLY);
                if (devnull < 0) {
                    perror("/dev/null");
                    _exit(1);
                }
                if (dup2(devnull, STDIN_FILENO) < 0) {
                    perror("dup2");
                    close(devnull);
                    _exit(1);
                }
                close(devnull);
            }

            for (int j = 0; j < pipe_count; j++) {
                close(pipes[j][0]);
                close(pipes[j][1]);
            }
            if (apply_redirection(input_files[i], output_files[i], appends[i]) < 0)
                _exit(1);
            execvp(commands[i][0], commands[i]);
            fprintf(stderr, "%s: %s\n", commands[i][0], strerror(errno));
            _exit(127);
        }

        if (pgid == 0)
            pgid = pid;
        if (setpgid(pid, pgid) < 0 && errno != EACCES && errno != ESRCH)
            perror("setpgid");
        launched++;
    }

    for (int i = 0; i < pipe_count; i++) {
        close(pipes[i][0]);
        close(pipes[i][1]);
    }
    if (launched == 0)
        return;

    if (background) {
        printf("[%ld]\n", (long)pgid);
        fflush(stdout);
        return;
    }

    if (shell_interactive && tcsetpgrp(shell_terminal, pgid) < 0)
        perror("tcsetpgrp");

    int remaining = launched;
    while (remaining > 0) {
        int status;
        pid_t result = waitpid(-pgid, &status, WUNTRACED);
        if (result > 0) {
            if (WIFSTOPPED(status)) {
                fprintf(stderr, "\n[process %ld suspended]\n", (long)result);
                break;
            }
            if (WIFEXITED(status) || WIFSIGNALED(status))
                remaining--;
        } else if (result < 0 && errno == EINTR) {
            continue;
        } else if (result < 0 && errno == ECHILD) {
            break;
        } else if (result < 0) {
            perror("waitpid");
            break;
        }
    }

    if (shell_interactive && tcsetpgrp(shell_terminal, shell_pgid) < 0)
        perror("tcsetpgrp");
}

int main(void)
{
    char *input = NULL;
    size_t buffer_size = 0;
    int should_exit = 0;
    int shell_status = 0;

    initialize_shell();
    printf("================================\n");
    printf("       Welcome to myshell\n");
    printf("================================\n\n");

    while (!should_exit) {
        printf("myshell> ");
        fflush(stdout);

        ssize_t nread = getline(&input, &buffer_size, stdin);
        if (nread < 0) {
            if (feof(stdin))
                break;
            if (errno == EINTR) {
                clearerr(stdin);
                continue;
            }
            perror("getline");
            break;
        }
        input[strcspn(input, "\n")] = '\0';
        if (input[0] == '\0')
            continue;

        char *storage = malloc(strlen(input) + 1);
        if (!storage) {
            perror("malloc");
            continue;
        }
        char *tokens[MAX_TOKENS];
        int token_count = tokenize(input, storage, tokens);
        if (token_count < 0) {
            fprintf(stderr, "myshell: invalid input or unmatched quote\n");
            free(storage);
            continue;
        }
        if (token_count == 0) {
            free(storage);
            continue;
        }

        int background = 0;
        if (strcmp(tokens[token_count - 1], "&") == 0) {
            background = 1;
            token_count--;
        }
        int valid = 1;
        for (int i = 0; i < token_count; i++) {
            if (strcmp(tokens[i], "&") == 0) {
                fprintf(stderr, "myshell: '&' must be at the end of the command\n");
                valid = 0;
                break;
            }
        }
        if (!valid || token_count == 0) {
            if (valid)
                fprintf(stderr, "myshell: missing command before '&'\n");
            free(storage);
            continue;
        }

        char **commands[MAX_COMMANDS] = {0};
        char *input_files[MAX_COMMANDS] = {0};
        char *output_files[MAX_COMMANDS] = {0};
        int appends[MAX_COMMANDS] = {0};
        int command_count = 0;
        int start = 0;

        for (int i = 0; i <= token_count; i++) {
            if (i == token_count || strcmp(tokens[i], "|") == 0) {
                if (command_count >= MAX_COMMANDS || i == start) {
                    fprintf(stderr, "myshell: invalid pipeline\n");
                    valid = 0;
                    break;
                }
                commands[command_count] = calloc(MAX_ARGS, sizeof(char *));
                if (!commands[command_count]) {
                    perror("calloc");
                    valid = 0;
                    break;
                }
                if (parse_command(&tokens[start], i - start, commands[command_count],
                                  &input_files[command_count], &output_files[command_count],
                                  &appends[command_count]) < 0) {
                    valid = 0;
                    break;
                }
                command_count++;
                start = i + 1;
            }
        }

        if (valid && command_count == 1 && !background &&
            (strcmp(commands[0][0], "cd") == 0 || strcmp(commands[0][0], "pwd") == 0 ||
             strcmp(commands[0][0], "help") == 0 || strcmp(commands[0][0], "exit") == 0)) {
            if (input_files[0] || output_files[0]) {
                fprintf(stderr, "myshell: redirection for built-ins is not supported\n");
            } else {
                execute_builtin(commands[0], &should_exit, &shell_status);
            }
        } else if (valid) {
            if (command_count == 1 &&
                (strcmp(commands[0][0], "cd") == 0 || strcmp(commands[0][0], "pwd") == 0 ||
                 strcmp(commands[0][0], "help") == 0 || strcmp(commands[0][0], "exit") == 0)) {
                fprintf(stderr, "myshell: built-in commands cannot run in background or pipeline\n");
            } else {
                launch_pipeline(commands, input_files, output_files, appends,
                                command_count, background);
            }
        }

        for (int i = 0; i < MAX_COMMANDS; i++)
            free(commands[i]);
        free(storage);
    }

    free(input);
    printf("\nGoodbye!\n");
    return shell_status;
}
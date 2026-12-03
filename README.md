# OS-Myshell-Repository

This project implements myshell, an interactive UNIX-like command-line interpreter written in C. The shell provides a custom prompt, built-in commands, execution of external programs, input/output redirection, pipelines, background execution, and basic terminal-signal handling. The implementation demonstrates operating-system concepts through process creation, program replacement, process synchronization, file-descriptor manipulation, interprocess communication, and signal handling.
The project was developed and tested incrementally. The evidence in this report records the setup of the Linux environment and functional tests performed for each module. Test results are described according to the screenshots and work documented during development; they should not be interpreted as a claim that every possible shell syntax or edge case is supported.

# Development Environment

Host operating system:	Windows
Linux environment:	Ubuntu 24.04 LTS running under WSL2
Programming language:	C
Compiler:	GCC 13.3.0
Build utility:	GNU Make 4.3
Execution terminal: Ubuntu Bash / WSL terminal

Ubuntu under WSL2 was used as the execution environment because the project relies on POSIX/Linux system interfaces such as fork(), execvp(), waitpid(), pipe(), open(), dup2(), and sigaction(). The source code can be edited in an editor such as Visual Studio Code, but compilation and execution were performed in the Ubuntu environment.


# Project Objectives and Scope

•	Provide an interactive Read-Eval-Print Loop (REPL) with a custom myshell> prompt.
•	Implement built-in commands that operate within the shell process.
•	Launch external programs through child processes and wait for foreground execution.
•	Support input redirection, output redirection, and append redirection.
•	Connect commands through single-stage and multi-stage pipelines.
•	Support background jobs and reap completed child processes.
•	Handle Ctrl+C and Ctrl+Z without unintentionally terminating the shell itself.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>

#define MAX_INPUT 1024
#define MAX_ARGS 64
#define MAX_HISTORY 100
#define MAX_LINES 500

// Historique des commandes
char history[MAX_HISTORY][MAX_INPUT];
int history_count = 0;

int last_status = 0;                    // Code de retour de la dernière commande ($?)
int last_bg_pid = 0;                    // PID du dernier processus lancé en arrière-plan ($!)

// Vaut 1 quand le shell attend lui-même un processus au premier plan.
// Le handler SIGCHLD ne doit alors pas le récupérer.
volatile sig_atomic_t foreground = 0;

void run_text(char *text);   // Déclarée ici car elle est aussi utilisée plus bas.

// Alias

// Remplace les alias par les commandes Linux correspondantes.
void apply_alias(char **args){
    if (strcmp(args[0], "list") == 0)    args[0] = "ls";
    if (strcmp(args[0], "show") == 0)    args[0] = "cat";
    if (strcmp(args[0], "copy") == 0)    args[0] = "cp";
    if (strcmp(args[0], "move") == 0)    args[0] = "mv";
    if (strcmp(args[0], "del") == 0)     args[0] = "rm";
    if (strcmp(args[0], "newdir") == 0)  args[0] = "mkdir";
    if (strcmp(args[0], "newfile") == 0) args[0] = "touch";
}

// Gestion des signaux

// SIGCHLD est envoyé lorsqu’un processus fils se termine.
// Si le shell n’attend pas un processus au premier plan, il récupère les fils terminés
// sans bloquer, pour éviter de laisser des processus zombies.
void sigchld_handler(int sig){
    (void)sig;
    if (foreground == 0){
        while (waitpid(-1, NULL, WNOHANG) > 0);
    }
}

// Substitution de commande

// Exécute une commande et récupère sa sortie dans result.
// Le fils écrit dans le pipe et le parent lit le résultat.
void command_substitution(char *cmd, char *result, int size){
    int fd[2];
    result[0] = '\0';
    if (pipe(fd) == -1){
        perror("pipe failed");
        return;
    }

    foreground = 1;          // Le parent attend ce processus.
    pid_t pid = fork();
    if (pid == 0){
        dup2(fd[1], 1);      // Redirige la sortie vers le pipe.
        close(fd[0]);
        close(fd[1]);
        run_text(cmd);
        exit(0);
    }

    close(fd[1]);
    int total = 0, n;
    while ((n = read(fd[0], result + total, size - 1 - total)) > 0){
        total += n;
    }
    result[total] = '\0';
    close(fd[0]);
    waitpid(pid, NULL, 0);
    foreground = 0;

    // Supprime les retours à la ligne à la fin et remplace les autres par des espaces.
    while (total > 0 && result[total - 1] == '\n') result[--total] = '\0';
    for (int k = 0; k < total; k++){
        if (result[k] == '\n') result[k] = ' ';
    }
}

// Expansion des variables et commandes

// Copie le texte en développant les variables et les substitutions de commandes.
// Les variables entre apostrophes ne sont pas développées.
void expand(char *src, char *dst, int size){
    int i = 0, j = 0;
    int in_single = 0, in_double = 0;

    while (src[i] != '\0' && j < size - 1){
        char value[MAX_INPUT] = "";

        if (src[i] == '\'' && !in_double) in_single = !in_single;
        if (src[i] == '"' && !in_single) in_double = !in_double;

        // Caractère normal : on le copie tel quel.
        if (in_single || (src[i] != '$' && src[i] != '`')){
            dst[j++] = src[i++];
            continue;
        }

        if (src[i] == '`'){                          // Substitution avec des accents graves.
            char *end = strchr(&src[i + 1], '`');
            if (end == NULL){ dst[j++] = src[i++]; continue; }
            char cmd[MAX_INPUT];
            snprintf(cmd, sizeof(cmd), "%.*s", (int)(end - &src[i + 1]), &src[i + 1]);
            command_substitution(cmd, value, sizeof(value));
            i = end - src + 1;
        }
        else if (src[i + 1] == '('){                 // Substitution avec $(...).
            int depth = 0, k = i + 1;
            while (src[k] != '\0'){
                if (src[k] == '(') depth++;
                if (src[k] == ')') depth--;
                if (depth == 0) break;
                k++;
            }
            if (src[k] == '\0'){
                fprintf(stderr, "missing ) after $(\n");
                break;
            }
            char cmd[MAX_INPUT];
            snprintf(cmd, sizeof(cmd), "%.*s", k - (i + 2), &src[i + 2]);
            command_substitution(cmd, value, sizeof(value));
            i = k + 1;
        }
        else if (src[i + 1] == '?'){                 // $?
            sprintf(value, "%d", last_status);
            i += 2;
        }
        else if (src[i + 1] == '!'){                 // $!
            if (last_bg_pid > 0) sprintf(value, "%d", last_bg_pid);
            i += 2;
        }
        else if (src[i + 1] == '{' || isalpha(src[i + 1]) || src[i + 1] == '_'){   // Variable d’environnement.
            char name[64];
            int k = 0;
            int brace = (src[i + 1] == '{');
            i += brace ? 2 : 1;
            while ((isalnum(src[i]) || src[i] == '_') && k < 63){
                name[k++] = src[i++];
            }
            name[k] = '\0';
            if (brace && src[i] == '}') i++;
            char *v = getenv(name);   // Les variables sont stockées dans l’environnement.
            if (v != NULL) snprintf(value, sizeof(value), "%s", v);
        }
        else{                                        // Le caractère $ n’introduit pas de variable.
            dst[j++] = src[i++];
            continue;
        }

        for (int k = 0; value[k] != '\0' && j < size - 1; k++){
            dst[j++] = value[k];
        }
    }
    dst[j] = '\0';
}

// Découpage de la ligne en arguments

// Comme strtok, mais les mots entre guillemets restent ensemble :
// say "a   b"  ->  args = {"say", "a   b"}
int split_words(char *line, char **args){
    int n = 0, i = 0;

    while (line[i] != '\0' && n < MAX_ARGS - 1){
        while (line[i] == ' ' || line[i] == '\t') i++;   // Ignore les espaces.
        if (line[i] == '\0') break;

        char *word = &line[i];
        int j = i;          // Le mot est réécrit sans les guillemets.
        char quote = 0;

        while (line[i] != '\0'){
            if (quote == 0 && (line[i] == ' ' || line[i] == '\t')) break;
            if (quote == 0 && (line[i] == '"' || line[i] == '\'')) quote = line[i];   // Début des guillemets.
            else if (line[i] == quote) quote = 0;                                    // Fin des guillemets.
            else line[j++] = line[i];
            i++;
        }
        if (line[i] != '\0') i++;
        line[j] = '\0';
        args[n++] = word;
    }
    args[n] = NULL;
    return n;
}

// Redirections

// Ouvre le fichier et redirige l’entrée (0) ou la sortie (1) avec dup2.
// Les descripteurs d’origine sont sauvegardés pour être restaurés ensuite.
int redirect(char **args, int *saved_stdin, int *saved_stdout){
    int cut = -1;   // Position de la première redirection.

    for (int j = 0; args[j] != NULL; j++){
        if (strcmp(args[j], ">") == 0 || strcmp(args[j], ">>") == 0 || strcmp(args[j], "<") == 0){

            if (args[j + 1] == NULL){
                fprintf(stderr, "missing file after %s\n", args[j]);
                return -1;
            }

            int fd;
            if (strcmp(args[j], ">") == 0)
                fd = open(args[j + 1], O_WRONLY | O_CREAT | O_TRUNC, 0644);
            else if (strcmp(args[j], ">>") == 0)
                fd = open(args[j + 1], O_WRONLY | O_CREAT | O_APPEND, 0644);
            else
                fd = open(args[j + 1], O_RDONLY);

            if (fd < 0){
                perror(args[j + 1]);
                return -1;
            }

            if (strcmp(args[j], "<") == 0){
                if (*saved_stdin == -1) *saved_stdin = dup(0);
                dup2(fd, 0);
            }
            else{
                if (*saved_stdout == -1) *saved_stdout = dup(1);
                dup2(fd, 1);
            }
            close(fd);

            if (cut == -1) cut = j;
            j++;   // Passe aussi le nom du fichier.
        }
    }

    if (cut != -1) args[cut] = NULL;
    return 0;
}

// Restaure les entrées et sorties après une redirection.
void restore(int *saved_stdin, int *saved_stdout){
    if (*saved_stdout != -1){
        dup2(*saved_stdout, 1);
        close(*saved_stdout);
        *saved_stdout = -1;
    }
    if (*saved_stdin != -1){
        dup2(*saved_stdin, 0);
        close(*saved_stdin);
        *saved_stdin = -1;
    }
}

// Commandes internes

// Exécute une commande interne et renvoie son code de retour,
// ou -1 si la commande n’est pas reconnue.
int run_builtin(char **args){

    if (strcmp(args[0], "quit") == 0){
        printf("see ya\n");
        exit(0);
    }

    if (strcmp(args[0], "go") == 0){
        char *dir = args[1];
        if (dir == NULL) dir = getenv("HOME");   // Sans argument, go revient au dossier personnel.
        if (chdir(dir) != 0){
            perror("go failed");
            return 1;
        }
        return 0;
    }

    if (strcmp(args[0], "path") == 0){
        char cwd[1024];
        if (getcwd(cwd, sizeof(cwd)) != NULL){
            printf("%s\n", cwd);
            return 0;
        }
        perror("path failed");
        return 1;
    }

    if (strcmp(args[0], "say") == 0){
        for (int j = 1; args[j] != NULL; j++){
            if (j > 1) printf(" ");   // Ajoute un espace entre les arguments.
            printf("%s", args[j]);
        }
        printf("\n");
        return 0;
    }

    if (strcmp(args[0], "info") == 0){
        printf("OCSH - Available Commands:\n");
        printf("go       - Change directory\n");
        printf("path     - Display current directory\n");
        printf("say      - Display text \n");
        printf("past     - Display command history\n");
        printf("info     - Display this help message\n");
        printf("osinfo   - Display Systèmes d'Exploitation -- UIR/ESIN\n");
        printf("quit     - Exit OCSH \n");
        printf("Aliases: list, show, copy, move, del, newdir, newfile\n");
        return 0;
    }

    if (strcmp(args[0], "osinfo") == 0){
        printf("Systèmes d'Exploitation -- UIR/ESIN\n");
        return 0;
    }

    if (strcmp(args[0], "past") == 0){
        for (int k = 0; k < history_count; k++){
            printf("%d  %s\n", k + 1, history[k]);
        }
        return 0;
    }

    if (strcmp(args[0], "export") == 0){
        // Ajoute les variables à l’environnement pour qu’elles soient accessibles aux processus fils.
        for (int j = 1; args[j] != NULL; j++){
            char *equal = strchr(args[j], '=');
            if (equal != NULL){
                *equal = '\0';
                setenv(args[j], equal + 1, 1);
            }
        }
        return 0;
    }

    return -1;   // La commande n’est pas interne.
}

// Exécution des commandes

// Convertit le résultat de waitpid en code de retour ($?).
int exit_code(int status){
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return 0;
}

// dans un fils : lance la commande (builtin ou programme) et ne revient pas
void child_run(char **args){
    signal(SIGINT, SIG_DFL);   // Le shell ignore Ctrl-C, mais les processus lancés peuvent le recevoir.
    apply_alias(args);
    int st = run_builtin(args);
    if (st != -1) exit(st);   // Une commande interne utilisée dans un pipe s’exécute dans le fils.
    execvp(args[0], args);
    perror("execvp failed");
    exit(127);
}

// Dans un pipe, la sortie de la première commande devient l’entrée de la seconde.
int run_pipe(char **cmd1, char **cmd2){
    int fd[2];   // fd[0] sert à lire et fd[1] à écrire.

    if (pipe(fd) == -1){
        perror("pipe failed");
        return 1;
    }

    foreground = 1;     // on attend les deux fils nous-mêmes

    pid_t pid1 = fork();
    if (pid1 == 0){
        dup2(fd[1], 1);     // Envoie la sortie dans le pipe.
        close(fd[0]);
        close(fd[1]);
        child_run(cmd1);
    }

    pid_t pid2 = fork();
    if (pid2 == 0){
        dup2(fd[0], 0);     // Lit l’entrée depuis le pipe.
        close(fd[0]);
        close(fd[1]);
        child_run(cmd2);
    }

    // Le parent ferme ses descripteurs pour que la seconde commande puisse détecter la fin du pipe.
    close(fd[0]);
    close(fd[1]);
    int status;
    waitpid(pid1, NULL, 0);
    waitpid(pid2, &status, 0);
    foreground = 0;
    return exit_code(status);
}

// Lance une commande au premier plan ou en arrière-plan.
int run_command(char **args, int background){

    int st = run_builtin(args);
    if (st != -1) return st;

    apply_alias(args);

    // Au premier plan, le shell attend le fils. En arrière-plan, SIGCHLD s’occupe de le récupérer.
    foreground = !background;
    pid_t pid = fork();

    if (pid == 0){
        signal(SIGINT, background ? SIG_IGN : SIG_DFL);   // Ctrl-C est transmis au processus au premier plan.
        execvp(args[0], args);
        perror("execvp failed");
        exit(127);
    }
    else if (pid < 0){
        perror("fork failed");
        foreground = 0;
        return 1;
    }

    if (background){
        last_bg_pid = pid;
        printf("[%d]\n", pid);   // Le shell n’attend pas le processus.
        return 0;
    }

    int status;
    waitpid(pid, &status, 0);
    foreground = 0;
    return exit_code(status);
}

// Vérifie si le texte est une affectation de variable.
int is_assignment(char *s){
    if (!isalpha(s[0]) && s[0] != '_') return 0;
    int k = 0;
    while (isalnum(s[k]) || s[k] == '_') k++;
    return s[k] == '=';
}

// Traite une ligne de commande.
void run_line(char *raw){
    char text[MAX_INPUT];
    char line[MAX_INPUT];

    // Supprime les espaces au début et à la fin.
    while (*raw == ' ' || *raw == '\t') raw++;
    snprintf(text, sizeof(text), "%s", raw);
    int len = strlen(text);
    while (len > 0 && (text[len - 1] == ' ' || text[len - 1] == '\t')){
        text[--len] = '\0';
    }
    if (len == 0) return;

    // Affectation d’une variable, par exemple X=5 ou X=$(path).
    if (is_assignment(text)){
        char *equal = strchr(text, '=');
        *equal = '\0';
        char value[MAX_INPUT];
        expand(equal + 1, value, sizeof(value));
        // Retire les guillemets qui entourent la valeur.
        int vlen = strlen(value);
        if (vlen >= 2 && (value[0] == '"' || value[0] == '\'') && value[vlen - 1] == value[0]){
            value[vlen - 1] = '\0';
            memmove(value, value + 1, vlen - 1);
        }
        setenv(text, value, 1);
        last_status = 0;
        return;
    }

    // Développe les variables et les substitutions.
    expand(text, line, sizeof(line));

    char *args[MAX_ARGS];
    int i = split_words(line, args);
    if (i == 0) return;

    // Vérifie si la commande doit tourner en arrière-plan.
    int background = 0;
    if (strcmp(args[i - 1], "&") == 0){
        background = 1;
        args[i - 1] = NULL;
        if (args[0] == NULL) return;
    }

    // Sépare les deux commandes du pipe.
    char **args2 = NULL;
    for (int j = 0; args[j] != NULL; j++){
        if (strcmp(args[j], "->") == 0){
            args[j] = NULL;
            args2 = &args[j + 1];
            break;
        }
    }
    if (args2 != NULL && (args[0] == NULL || args2[0] == NULL)){
        fprintf(stderr, "missing command next to ->\n");
        last_status = 2;
        return;
    }

    // Traite les redirections.
    int saved_stdin = -1, saved_stdout = -1;
    if (redirect(args, &saved_stdin, &saved_stdout) == -1 ||
        (args2 != NULL && redirect(args2, &saved_stdin, &saved_stdout) == -1)){
        restore(&saved_stdin, &saved_stdout);
        last_status = 1;
        return;
    }

    if (args[0] != NULL){
        if (args2 != NULL)
            last_status = run_pipe(args, args2);
        else
            last_status = run_command(args, background);
    }

    restore(&saved_stdin, &saved_stdout);
}

// Instructions de script : if, while et for

// Vérifie si une instruction commence par le mot indiqué.
int starts_with(char *s, char *word){
    int n = strlen(word);
    return strncmp(s, word, n) == 0 && (s[n] == ' ' || s[n] == '\0');
}

int opens_block(char *s){
    return starts_with(s, "if") || starts_with(s, "while") || starts_with(s, "for");
}

int closes_block(char *s){
    return strcmp(s, "fi") == 0 || strcmp(s, "done") == 0;
}

// Ajoute une instruction à la liste. Sépare aussi then, do et else.
void add_instruction(char **list, int *n, char *text){
    while (*text == ' ' || *text == '\t') text++;
    int len = strlen(text);
    while (len > 0 && (text[len - 1] == ' ' || text[len - 1] == '\t' || text[len - 1] == '\r')){
        text[--len] = '\0';
    }
    if (len == 0 || *n >= MAX_LINES) return;

    char *keywords[] = {"then", "do", "else"};
    for (int k = 0; k < 3; k++){
        if (starts_with(text, keywords[k])){
            list[(*n)++] = strdup(keywords[k]);
            add_instruction(list, n, text + strlen(keywords[k]));
            return;
        }
    }
    list[(*n)++] = strdup(text);
}

// Sépare le texte en instructions, sans couper à l’intérieur des guillemets ou parenthèses.
// (pas entre guillemets ni dans $(...)), et après un '&'
int split_instructions(char *text, char **list){
    char piece[MAX_INPUT];
    int n = 0, j = 0;
    char quote = 0;
    int parens = 0;

    for (int i = 0; ; i++){
        char c = text[i];

        // Ignore les commentaires jusqu’à la fin de la ligne.
        if (c == '#' && quote == 0 && (j == 0 || piece[j - 1] == ' ' || piece[j - 1] == '\t')){
            while (text[i + 1] != '\0' && text[i + 1] != '\n') i++;
            continue;
        }

        // Permet d’enchaîner une commande en arrière-plan avec la suivante.
        if (c == '&' && quote == 0 && parens == 0){
            piece[j++] = '&';
            piece[j] = '\0';
            add_instruction(list, &n, piece);
            j = 0;
            continue;
        }

        if (c == '\0' || ((c == '\n' || c == ';') && quote == 0 && parens == 0)){
            piece[j] = '\0';
            add_instruction(list, &n, piece);
            j = 0;
            if (c == '\0') break;
            continue;
        }

        if (quote == 0 && (c == '"' || c == '\'')) quote = c;
        else if (c == quote) quote = 0;
        else if (quote == 0 && c == '(') parens++;
        else if (quote == 0 && c == ')' && parens > 0) parens--;

        if (j < MAX_INPUT - 2) piece[j++] = c;
    }
    return n;
}

// Cherche la fin du bloc commencé à la position start.
// (on compte la profondeur pour les blocs l'un dans l'autre)
int find_end(char **list, int start, int end){
    int depth = 0;
    for (int k = start; k < end; k++){
        if (opens_block(list[k])) depth++;
        else if (closes_block(list[k])){
            depth--;
            if (depth == 0) return k;
        }
    }
    return -1;
}

// Cherche un mot-clé au niveau courant, sans entrer dans les blocs imbriqués.
int find_keyword(char **list, int start, int end, char *word){
    int depth = 0;
    for (int k = start; k < end; k++){
        if (opens_block(list[k])) depth++;
        else if (closes_block(list[k])) depth--;
        else if (depth == 0 && strcmp(list[k], word) == 0) return k;
    }
    return -1;
}

// Exécute les instructions comprises entre start et end.
void run_block(char **list, int start, int end){
    int k = start;

    while (k < end){

        if (starts_with(list[k], "if")){
            // Structure if / then / else / fi.
            int pos_fi = find_end(list, k, end);
            int pos_then = find_keyword(list, k + 1, pos_fi, "then");
            if (pos_fi == -1 || pos_then == -1){
                fprintf(stderr, "syntax error: if without then or fi\n");
                return;
            }
            int pos_else = find_keyword(list, pos_then + 1, pos_fi, "else");

            run_line(list[k] + 2);   // Le code de retour 0 signifie que la condition est vraie.
            if (last_status == 0)
                run_block(list, pos_then + 1, pos_else != -1 ? pos_else : pos_fi);
            else if (pos_else != -1)
                run_block(list, pos_else + 1, pos_fi);
            k = pos_fi + 1;
        }

        else if (starts_with(list[k], "while")){
            // Structure while / do / done.
            int pos_done = find_end(list, k, end);
            int pos_do = find_keyword(list, k + 1, pos_done, "do");
            if (pos_done == -1 || pos_do == -1){
                fprintf(stderr, "syntax error: while without do or done\n");
                return;
            }
            while (1){
                run_line(list[k] + 5);   // Réévalue la condition à chaque tour.
                if (last_status != 0) break;
                run_block(list, pos_do + 1, pos_done);
            }
            k = pos_done + 1;
        }

        else if (starts_with(list[k], "for")){
            // Structure for / in / do / done.
            int pos_done = find_end(list, k, end);
            int pos_do = find_keyword(list, k + 1, pos_done, "do");
            char name[64], values[MAX_INPUT];
            int pos = 0;
            if (pos_done == -1 || pos_do == -1 ||
                sscanf(list[k], "for %63s in %n", name, &pos) != 1 || pos == 0){
                fprintf(stderr, "syntax error: for X in ... ; do ... ; done\n");
                return;
            }
            expand(list[k] + pos, values, sizeof(values));   // Développe aussi les substitutions comme $(list).

            // Garde les valeurs avant de commencer la boucle.
            char *words[MAX_ARGS];
            int count = 0;
            char *w = strtok(values, " \t");
            while (w != NULL && count < MAX_ARGS){
                words[count++] = strdup(w);
                w = strtok(NULL, " \t");
            }
            for (int m = 0; m < count; m++){
                setenv(name, words[m], 1);
                run_block(list, pos_do + 1, pos_done);
                free(words[m]);
            }
            k = pos_done + 1;
        }

        else if (strcmp(list[k], "then") == 0 || strcmp(list[k], "else") == 0 ||
                 strcmp(list[k], "do") == 0 || closes_block(list[k])){
            fprintf(stderr, "syntax error near %s\n", list[k]);
            return;
        }

        else{
            run_line(list[k]);   // Commande classique.
            k++;
        }
    }
}

// Exécute un texte complet, qu’il vienne du terminal ou d’un script.
void run_text(char *text){
    char *list[MAX_LINES];
    int n = split_instructions(text, list);
    run_block(list, 0, n);
    for (int k = 0; k < n; k++) free(list[k]);
}

// Exécute un fichier de commandes.
void run_file(char *filename){
    FILE *f = fopen(filename, "r");
    if (f == NULL){
        perror(filename);
        last_status = 127;
        return;
    }
    char *text = malloc(100000);
    int n = fread(text, 1, 100000 - 1, f);
    text[n] = '\0';
    fclose(f);
    run_text(text);
    free(text);
}

// Programme principal

void add_to_history(char *text){
    if (history_count < MAX_HISTORY){
        snprintf(history[history_count], MAX_INPUT, "%s", text);
        history_count++;
    }
    else{
        for (int k = 1; k < MAX_HISTORY; k++){
            strcpy(history[k - 1], history[k]);
        }
        snprintf(history[MAX_HISTORY - 1], MAX_INPUT, "%s", text);
    }
}

int main(int argc, char *argv[]){

    setbuf(stdout, NULL);   // Affiche directement les sorties.
    signal(SIGINT, SIG_IGN);   // Ctrl-C ne doit pas tuer le shell
    signal(SIGCHLD, sigchld_handler);

    // Exécution d’un fichier passé en argument.
    if (argc > 1){
        run_file(argv[1]);
        return last_status;
    }

    // Charge le fichier de configuration au démarrage.
    char rc[512];
    snprintf(rc, sizeof(rc), "%s/.ocshrc", getenv("HOME"));
    if (access(rc, R_OK) == 0) run_file(rc);

    char input[MAX_INPUT];

    while(1){

        // Récupère les processus en arrière-plan qui sont terminés.
        while (waitpid(-1, NULL, WNOHANG) > 0);

        printf("ocsh> ");

        if (fgets(input, MAX_INPUT, stdin) == NULL){   // Fin de l’entrée (Ctrl-D).
            printf("see ya\n");
            break;
        }
        input[strcspn(input, "\n")] = '\0';
        if (input[0] == '\0') continue;

        add_to_history(input);
        run_text(input);
    }

    return 0;
}

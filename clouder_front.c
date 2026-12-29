/* clouder_front.c - tokenizer and token cursor of the compiler */
static const char *f_name[MAX_FUNCS];
static int f_params[MAX_FUNCS], f_body[MAX_FUNCS], f_after[MAX_FUNCS];
static int func_count, n_imports;

/* ---------------------------------------------------------- tokenizer */

static void tokenize(const char *s);

static void add_token(int kind, i64 value) {
    if (tok_count >= MAX_TOKENS - 1) die("program is too big", 0);
    tok_kind[tok_count] = kind;
    tok_val[tok_count] = value;
    tok_line[tok_count] = cur_line;
    tok_file[tok_count] = cur_file;
    tok_count++;
}

static char *load_source(const char *path) {
    FILE *f = fopen(path, "rb");
    char *p;
    size_t n;
    if (!f) die("cannot open file:", path);
    p = cld_alloc_atomic(SRC_MAX);
    n = fread(p, 1, SRC_MAX - 1, f);
    if (ferror(f)) die("cannot open file:", path);
    fclose(f);
    if (n >= SRC_MAX - 1) die("source file is too big", path);
    return p;
}

static void load_import(char *path) {
    int i, line = cur_line;
    const char *file = cur_file;
    char *source;
    for (i = 0; i < n_imports; i++) if (!strcmp(imports[i], path)) return;
    if (n_imports >= MAX_IMPORTS) die("too many imports", 0);
    imports[n_imports++] = path;
    source = load_source(path);
    cur_file = path;
    cur_line = 1;
    tokenize(source);
    cur_file = file;
    cur_line = line;
}

static int is_word(char c) {
    return c == '_' || (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static int hex_digit(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 :
           c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static void tokenize(const char *s) {
    static const struct { const char *name; int kind; } words[] = {
        { "act", T_FN }, { "seal", T_LET }, { "box", T_VAR }, { "when", T_IF }, { "otherwise", T_ELSE },
        { "orwhen", T_ORWHEN }, { "during", T_WHILE }, { "stop", T_BREAK }, { "skip", T_CONTINUE },
        { "give", T_RETURN }, { "each", T_FOR }, { "inside", T_IN }, { "use", T_IMPORT }, { 0, 0 } };
    static const struct { char a, b; int kind; } pairs[] = {
        { '=', '=', T_EQ }, { '!', '=', T_NE }, { '<', '=', T_LE }, { '>', '=', T_GE },
        { '+', '=', T_ADDA }, { '-', '=', T_SUBA }, { '*', '=', T_MULA }, { '/', '=', T_DIVA },
        { '%', '=', T_MODA }, { '&', '&', T_ANDAND },
        { '*', '*', T_POW }, { '<', '<', T_SHL }, { '>', '>', T_SHR }, { '=', '>', T_FATARROW },
        { '&', '=', T_ANDA }, { '|', '=', T_ORA }, { '^', '=', T_XORA },
        { '|', '|', T_OROR }, { '|', '>', T_PIPE }, { '~', '>', T_DOTDOT }, { '-', '>', T_ARROW }, { 0, 0, 0 } };
    if (!strncmp(s, "\xEF\xBB\xBF", 3)) s += 3;
    while (*s) {
        unsigned char c = (unsigned char)*s;
        if (c == '\n') { cur_line++; s++; }
        else if (c <= ' ') s++;
        else if (c == '/' && s[1] == '/') { while (*s && *s != '\n') s++; }
        else if (c == '/' && s[1] == '*') {
            for (s += 2; *s && !(s[0] == '*' && s[1] == '/'); s++) if (*s == '\n') cur_line++;
            if (!*s) die("unterminated comment", 0);
            s += 2;
        } else if (c == '\'') {          /* 'a' is the number of the character */
            int v;
            s++;
            if (!*s || *s == '\n' || *s == '\'') die("bad character literal", 0);
            v = (unsigned char)*s++;
            if (v == '\\') {
                v = (unsigned char)*s++;
                v = v == 'n' ? '\n' : v == 't' ? '\t' : v == 'r' ? '\r' : v == '0' ? 0 : v;
            }
            if (*s != '\'') die("bad character literal", 0);
            s++;
            add_token(T_NUM, v);
        }
        else if (c == '"') {
            size_t n = 0;
            char *text, *p;
            s++;
            for (;;) {
                if (!s[n] || s[n] == '\n') die("unterminated string", 0);
                if (s[n] == '"') break;
                if (s[n] == '\\') { if (!s[n + 1]) die("unterminated string", 0); n++; }
                n++;
            }
            text = p = cld_alloc(n + 1);
            while (*s != '"') {
                char ch = *s++;
                if (ch == '\\') {
                    ch = *s++;
                    if (ch == 'n') ch = '\n';
                    else if (ch == 't') ch = '\t';
                    else if (ch == 'r') ch = '\r';
                    else if (ch == 'e') ch = 27;
                    else if (ch == 'x' && hex_digit(s[0]) >= 0 && hex_digit(s[1]) >= 0 &&
                             (hex_digit(s[0]) || hex_digit(s[1]))) {
                        ch = (char)(hex_digit(s[0]) * 16 + hex_digit(s[1]));
                        s += 2;
                    }
                }
                *p++ = ch;
            }
            s++;
            if (tok_count && tok_kind[tok_count - 1] == T_IMPORT) { tok_count--; load_import(text); }
            else add_token(T_STR, (i64)text);
        } else if (c >= '0' && c <= '9') {
            uint64_t n = 0;
            int base = 10, d;
            if (c == '0' && (s[1] == 'x' || s[1] == 'b' || s[1] == 'o')) {
                base = s[1] == 'x' ? 16 : s[1] == 'b' ? 2 : 8;
                s += 2;
                if (hex_digit(*s) < 0 || hex_digit(*s) >= base) die("bad number", 0);
            }
            for (;;) {
                if (*s == '_' && hex_digit(s[1]) >= 0 && hex_digit(s[1]) < base) s++;
                d = hex_digit(*s);
                if (d < 0 || d >= base) break;
                n = n * (uint64_t)base + (uint64_t)d;
                s++;
            }
            add_token(T_NUM, (i64)n);
        } else if (is_word((char)c)) {
            size_t n = 0;
            char *word;
            int k;
            while (is_word(s[n])) n++;
            word = cld_dup(s, n);
            s += n;
            for (k = 0; words[k].name && strcmp(words[k].name, word); k++) {}
            if (words[k].name) add_token(words[k].kind, (i64)word);
            else add_token(T_ID, (i64)cld_intern(word));
        } else {
            static const struct { const char *s; int kind; } triples[] = {
                { "**=", T_POWA }, { "<<=", T_SHLA }, { ">>=", T_SHRA }, { "~>=", T_DOTDOTEQ }, { 0, 0 } };
            int k;
            if (c >= 128) die("unexpected character", 0);
            for (k = 0; triples[k].s && strncmp(s, triples[k].s, 3); k++) {}
            if (triples[k].s) { add_token(triples[k].kind, 0); s += 3; continue; }
            for (k = 0; pairs[k].a && !(pairs[k].a == s[0] && pairs[k].b == s[1]); k++) {}
            if (pairs[k].a) { add_token(pairs[k].kind, 0); s += 2; }
            else { add_token(c, 0); s++; }
        }
    }
}

/* ---------------------------------------------------------- cursor */

static int cur(void) { return tok_kind[tok_idx]; }
static void adv(void) { if (cur() != T_EOF) tok_idx++; }
static int accept_tok(int k) { if (cur() != k) return 0; adv(); return 1; }
static void expect(int k, const char *message) { if (!accept_tok(k)) die(message, 0); }
static const char *expect_name(void) {
    const char *name;
    if (cur() != T_ID) die("name expected", 0);
    name = (const char *)tok_val[tok_idx];
    adv();
    return name;
}

static void skip_block(void) {
    int start = tok_idx, level = 1;
    if (tok_after[start]) { tok_idx = tok_after[start]; return; }
    expect('{', "'{' expected");
    while (level) {
        int k = cur();
        if (k == T_EOF) die("'}' expected", 0);
        adv();
        if (k == '{') level++;
        else if (k == '}') level--;
    }
    tok_after[start] = tok_idx;
}

static void skip_group(void) {
    int level = 0;
    do {
        int k = cur();
        if (k == T_EOF) die("')' expected", 0);
        adv();
        if (k == '(' || k == '[') level++;
        else if (k == ')' || k == ']') level--;
    } while (level);
}

/* ---------------------------------------------------------- symbols */

static int find_func(const char *name) {
    int i;
    for (i = 0; i < func_count; i++) if (!strcmp(f_name[i], name)) return i;
    return -1;
}

static void scan_funcs(void) {
    tok_idx = 0;
    while (cur() != T_EOF) {
        const char *name;
        if (cur() == '{') { skip_block(); continue; }
        if (cur() != T_FN) { adv(); continue; }
        adv();
        if (func_count >= MAX_FUNCS) die("too many functions", 0);
        name = expect_name();
        if (find_func(name) >= 0) die("function defined twice:", name);
        f_name[func_count] = name;
        expect('(', "'(' expected");
        f_params[func_count] = tok_idx;
        while (cur() != ')') {
            if (cur() == T_EOF) die("')' expected", 0);
            adv();
        }
        adv();
        if (cur() == T_ID && !strcmp((const char *)tok_val[tok_idx], "gives")) { adv(); expect_name(); }
        f_body[func_count] = tok_idx;
        if (accept_tok('=')) {              /* one line function */
            while (cur() != ';') {
                if (cur() == T_EOF) die("';' expected after a one line act", 0);
                adv();
            }
            adv();
        } else {
            if (cur() != '{') die("'{' or '=' expected", 0);
            skip_block();
        }
        f_after[func_count++] = tok_idx;
    }
}

static int is_assign(int k) { return k == '=' || (k >= T_ADDA && k <= T_SHRA); }
static int plain_op(int k) {
    static const int ops[] = { '+', '-', '*', '/', '%', T_POW, '&', '|', '^', T_SHL, T_SHR };
    return ops[k - T_ADDA];
}


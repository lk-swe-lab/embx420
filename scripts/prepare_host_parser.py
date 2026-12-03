"""Adapt BNFC 2.9.6.1 C output for the main AiShell compatibility grammar."""
from pathlib import Path
import re
import sys


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise ValueError(f'Unexpected generated parser template: {old!r}')
    return text.replace(old, new, 1)


def prepare_parser(path):
    # Ownership-transfer wrapper and destructors from the sidequest adapter.
    text = path.read_text()
    types = re.findall(r'^%type\s+<(\w+)>\s+(\w+)\s*$', text, re.M)
    if ('input_', 'Input') not in types:
        raise ValueError('Expected typed BNFC Input')
    destructors = ['%destructor { free($$); } <_string>']
    destructors += [f'%destructor {{ free_{category}($$); }} <{field}>'
                    for field, category in types]
    text = replace_once(text, '%pure_parser\n', '%define api.pure full\n')
    text = replace_once(text, '%start Input\n', '\n'.join(destructors) +
                        '\n\n%token END 0\n%start ShellStart\n')
    # Do not transfer ownership on a default reduction before EOF is known.
    text = replace_once(text, '\n%%\n\nListWord',
                        '\n%%\n\nShellStart : Input END '
                        '{ result->input_ = $1; } ;\n\nListWord')
    # 256 words plus two slots per pending pipe, plus parser state, fit in 512.
    # Bound recursive AST cleanup on over-limit and malformed input.
    text = replace_once(text, '#define YYMAXDEPTH 10000000',
                        '#define YYMAXDEPTH 512')
    # The line adapter reports one error without echoing user input bytes.
    text = replace_once(text,
                        '  fprintf(stderr, "error: %d,%d: %s at %s\\n",\n'
                        '    loc->first_line, loc->first_column, msg, '
                        'grammar_get_text(scanner));',
                        '  (void)loc; (void)scanner; (void)result; (void)msg;')
    path.write_text(text)


def prepare_lexer(path):
    text = path.read_text()
    # Flex describes all six ASCII delimiters and accepts arbitrary other
    # bytes. The line reader excludes newline and NUL from the input string.
    word = r'''([^ \t\r\n\f\v|&;<>\\"']|\\.|'[^']*'|\"([^"\\]|\\.)*\")+'''
    text = replace_once(text, '<INITIAL>{LETTER}+', '<INITIAL>' + word)
    text = replace_once(text, r'<INITIAL>[ \t\r\n\f]',
                        r'<INITIAL>[ \t\r\n\f\v]')
    text = replace_once(text, 'return T_Word;',
                        'return yylval->_string ? T_Word : _ERROR_;')
    path.write_text(text)


if __name__ == '__main__':
    directory = Path(sys.argv[1])
    prepare_parser(directory / 'Grammar.y')
    prepare_lexer(directory / 'Grammar.l')

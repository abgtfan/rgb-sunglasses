/**
 * RGBScript v0 phone-local compiler.
 *
 * RGBScript is a deterministic, integer-only expression language for one RGB
 * value per display pixel. This plain TypeScript compiler emits WebAssembly
 * bytes directly, so it runs under Hermes without Node, eval, WebAssembly, a
 * native toolchain, or a network build service.
 *
 *   red = (x * 7 + time / 8) & 255;
 *   green = (y * 23 + time / 12) & 255;
 *   blue = ((x + y) * 11 + time / 16) & 255;
 *
 * Values are x, y, accumulated time, tick dt, and parameters p0 through p7.
 */

export const RGBSCRIPT_LANGUAGE = 'rgbscript';
export const RGBSCRIPT_VERSION = 0;
export const RGBSCRIPT_MAX_SOURCE_BYTES = 4096;
export const RGBSCRIPT_MAX_WASM_BYTES = 2048;

const RGBSCRIPT_MAX_EXPRESSION_DEPTH = 64;
const RGBSCRIPT_MAX_EXPRESSION_NODES = 256;

export interface RgbScriptCompileResult {
    wasm: Uint8Array;
    usedParameters: readonly number[];
    sourceLanguage: typeof RGBSCRIPT_LANGUAGE;
    compilerVersion: typeof RGBSCRIPT_VERSION;
}

export class RgbScriptCompileError extends Error {
    constructor(message: string, readonly line: number, readonly column: number) {
        super(`${message} (${line}:${column})`);
        this.name = 'RgbScriptCompileError';
    }
}

type TokenKind = 'identifier' | 'number' | 'symbol' | 'eof';
interface Token { kind: TokenKind; text: string; line: number; column: number }

type Expression =
    | { kind: 'constant'; value: number }
    | { kind: 'variable'; name: string }
    | { kind: 'unary'; operator: string; operand: Expression }
    | { kind: 'binary'; operator: string; left: Expression; right: Expression }
    | { kind: 'conditional'; condition: Expression; whenTrue: Expression; whenFalse: Expression };

interface Program {
    red: Expression;
    green: Expression;
    blue: Expression;
    usedParameters: Set<number>;
}

function utf8Bytes(value: string): Uint8Array {
    const bytes: number[] = [];
    for (let index = 0; index < value.length; ++index) {
        let codePoint = value.charCodeAt(index);
        if (codePoint >= 0xd800 && codePoint <= 0xdbff) {
            const low = value.charCodeAt(index + 1);
            if (low >= 0xdc00 && low <= 0xdfff) {
                codePoint = 0x10000 + ((codePoint - 0xd800) << 10) + (low - 0xdc00);
                ++index;
            } else {
                codePoint = 0xfffd;
            }
        } else if (codePoint >= 0xdc00 && codePoint <= 0xdfff) {
            codePoint = 0xfffd;
        }

        if (codePoint <= 0x7f) {
            bytes.push(codePoint);
        } else if (codePoint <= 0x7ff) {
            bytes.push(0xc0 | (codePoint >> 6), 0x80 | (codePoint & 0x3f));
        } else if (codePoint <= 0xffff) {
            bytes.push(
                0xe0 | (codePoint >> 12),
                0x80 | ((codePoint >> 6) & 0x3f),
                0x80 | (codePoint & 0x3f)
            );
        } else {
            bytes.push(
                0xf0 | (codePoint >> 18),
                0x80 | ((codePoint >> 12) & 0x3f),
                0x80 | ((codePoint >> 6) & 0x3f),
                0x80 | (codePoint & 0x3f)
            );
        }
    }
    return Uint8Array.from(bytes);
}

const PRECEDENCE: Readonly<Record<string, number>> = {
    '|': 1, '^': 2, '&': 3,
    '==': 4, '!=': 4,
    '<': 5, '<=': 5, '>': 5, '>=': 5,
    '<<': 6, '>>': 6,
    '+': 7, '-': 7,
    '*': 8, '/': 8, '%': 8,
};

class Lexer {
    private offset = 0;
    private line = 1;
    private column = 1;

    constructor(private readonly source: string) {}

    next(): Token {
        this.skipTrivia();
        const line = this.line;
        const column = this.column;
        const first = this.peek();
        if (first === '') return { kind: 'eof', text: '', line, column };

        if (/[A-Za-z_]/.test(first)) {
            let text = '';
            while (/[A-Za-z0-9_]/.test(this.peek())) text += this.take();
            return { kind: 'identifier', text, line, column };
        }
        if (/[0-9]/.test(first)) {
            let text = this.take();
            if (text === '0' && /[xX]/.test(this.peek())) {
                text += this.take();
                if (!/[0-9A-Fa-f]/.test(this.peek())) {
                    throw new RgbScriptCompileError('Expected hexadecimal digits', line, column);
                }
                while (/[0-9A-Fa-f]/.test(this.peek())) text += this.take();
            } else {
                while (/[0-9]/.test(this.peek())) text += this.take();
            }
            return { kind: 'number', text, line, column };
        }

        const pair = first + this.peek(1);
        if (['<<', '>>', '<=', '>=', '==', '!='].includes(pair)) {
            this.take();
            this.take();
            return { kind: 'symbol', text: pair, line, column };
        }
        if ('=;()+-*/%&|^~!<>?:'.includes(first)) {
            this.take();
            return { kind: 'symbol', text: first, line, column };
        }
        throw new RgbScriptCompileError(`Unexpected character ${JSON.stringify(first)}`, line, column);
    }

    private skipTrivia() {
        for (;;) {
            while (/\s/.test(this.peek())) this.take();
            if (this.peek() !== '/' || this.peek(1) !== '/') return;
            while (this.peek() !== '' && this.peek() !== '\n') this.take();
        }
    }

    private peek(ahead = 0): string { return this.source[this.offset + ahead] ?? ''; }

    private take(): string {
        const value = this.peek();
        if (value === '') return value;
        ++this.offset;
        if (value === '\n') {
            ++this.line;
            this.column = 1;
        } else {
            ++this.column;
        }
        return value;
    }
}

class Parser {
    private token: Token;
    private readonly usedParameters = new Set<number>();
    private expressionDepth = 0;
    private expressionNodes = 0;

    constructor(private readonly lexer: Lexer) { this.token = lexer.next(); }

    parse(): Program {
        const channels = new Map<string, Expression>();
        while (this.token.kind !== 'eof') {
            const channel = this.expectKind('identifier');
            if (!['red', 'green', 'blue'].includes(channel.text)) {
                this.fail(channel, `Expected red, green, or blue, not ${channel.text}`);
            }
            if (channels.has(channel.text)) this.fail(channel, `Duplicate ${channel.text} assignment`);
            this.expect('=');
            channels.set(channel.text, this.parseConditional());
            this.expect(';');
        }
        for (const channel of ['red', 'green', 'blue']) {
            if (!channels.has(channel)) this.fail(this.token, `Missing ${channel} assignment`);
        }
        return {
            red: channels.get('red')!,
            green: channels.get('green')!,
            blue: channels.get('blue')!,
            usedParameters: this.usedParameters,
        };
    }

    private parseConditional(): Expression {
        return this.withExpressionDepth(() => {
            const condition = this.parseBinary(1);
            if (!this.accept('?')) return condition;
            const whenTrue = this.parseConditional();
            this.expect(':');
            const whenFalse = this.parseConditional();
            return this.expression({ kind: 'conditional', condition, whenTrue, whenFalse });
        });
    }

    private parseBinary(minimum: number): Expression {
        let left = this.parseUnary();
        for (;;) {
            const precedence = PRECEDENCE[this.token.text];
            if (precedence === undefined || precedence < minimum) return left;
            const operator = this.token.text;
            this.advance();
            left = this.expression({
                kind: 'binary',
                operator,
                left,
                right: this.parseBinary(precedence + 1),
            });
        }
    }

    private parseUnary(): Expression {
        return this.withExpressionDepth(() => {
            if (['+', '-', '~', '!'].includes(this.token.text)) {
                const operator = this.token.text;
                this.advance();
                return this.expression({ kind: 'unary', operator, operand: this.parseUnary() });
            }
            return this.parsePrimary();
        });
    }

    private parsePrimary(): Expression {
        if (this.accept('(')) {
            const expression = this.parseConditional();
            this.expect(')');
            return expression;
        }
        if (this.token.kind === 'number') {
            const token = this.token;
            this.advance();
            const value = Number(token.text);
            if (!Number.isInteger(value) || value > 0x7fffffff) {
                this.fail(token, 'Integer literal must fit signed 32 bits');
            }
            return this.expression({ kind: 'constant', value });
        }
        if (this.token.kind === 'identifier') {
            const token = this.token;
            this.advance();
            if (['x', 'y', 'time', 'dt'].includes(token.text)) {
                return this.expression({ kind: 'variable', name: token.text });
            }
            const match = /^p([0-7])$/.exec(token.text);
            if (match) {
                this.usedParameters.add(Number(match[1]));
                return this.expression({ kind: 'variable', name: token.text });
            }
            this.fail(token, `Unknown value ${token.text}`);
        }
        this.fail(this.token, 'Expected an integer expression');
    }

    private accept(text: string): boolean {
        if (this.token.text !== text) return false;
        this.advance();
        return true;
    }
    private expect(text: string) {
        if (!this.accept(text)) this.fail(this.token, `Expected ${text}`);
    }
    private expectKind(kind: TokenKind): Token {
        if (this.token.kind !== kind) this.fail(this.token, `Expected ${kind}`);
        const result = this.token;
        this.advance();
        return result;
    }
    private advance() { this.token = this.lexer.next(); }
    private expression<T extends Expression>(value: T): T {
        ++this.expressionNodes;
        if (this.expressionNodes > RGBSCRIPT_MAX_EXPRESSION_NODES) {
            this.fail(this.token, `Expression exceeds ${RGBSCRIPT_MAX_EXPRESSION_NODES} operations`);
        }
        return value;
    }
    private withExpressionDepth<T>(parse: () => T): T {
        if (this.expressionDepth >= RGBSCRIPT_MAX_EXPRESSION_DEPTH) {
            this.fail(this.token, `Expression nesting exceeds ${RGBSCRIPT_MAX_EXPRESSION_DEPTH}`);
        }
        ++this.expressionDepth;
        try {
            return parse();
        } finally {
            --this.expressionDepth;
        }
    }
    private fail(token: Token, message: string): never {
        throw new RgbScriptCompileError(message, token.line, token.column);
    }
}

class ByteWriter {
    readonly values: number[] = [];
    byte(value: number) { this.values.push(value & 0xff); }
    append(values: readonly number[] | Uint8Array) {
        for (const value of values) this.byte(value);
    }
    unsigned(value: number) {
        do {
            let byte = value & 0x7f;
            value >>>= 7;
            if (value !== 0) byte |= 0x80;
            this.byte(byte);
        } while (value !== 0);
    }
    signed(value: number) {
        value |= 0;
        for (;;) {
            let byte = value & 0x7f;
            value >>= 7;
            const done = (value === 0 && (byte & 0x40) === 0) ||
                (value === -1 && (byte & 0x40) !== 0);
            if (!done) byte |= 0x80;
            this.byte(byte);
            if (done) return;
        }
    }
    string(value: string) {
        const bytes = utf8Bytes(value);
        this.unsigned(bytes.length);
        this.append(bytes);
    }
    finish(): Uint8Array { return Uint8Array.from(this.values); }
}

const I32 = 0x7f;
const EMPTY_BLOCK = 0x40;
const op = {
    end: 0x0b, loop: 0x03, if: 0x04, else: 0x05, brIf: 0x0d, call: 0x10,
    localGet: 0x20, localSet: 0x21, globalGet: 0x23, globalSet: 0x24,
    i32Const: 0x41, eqz: 0x45, eq: 0x46, ne: 0x47,
    ltSigned: 0x48, gtSigned: 0x4a, leSigned: 0x4c, geSigned: 0x4e,
    add: 0x6a, subtract: 0x6b, multiply: 0x6c, divideSigned: 0x6d,
    remainderSigned: 0x6f, and: 0x71, or: 0x72, xor: 0x73,
    shiftLeft: 0x74, shiftRightSigned: 0x75,
} as const;

const BINARY_OPCODE: Readonly<Record<string, number>> = {
    '+': op.add, '-': op.subtract, '*': op.multiply,
    '/': op.divideSigned, '%': op.remainderSigned,
    '&': op.and, '|': op.or, '^': op.xor,
    '<<': op.shiftLeft, '>>': op.shiftRightSigned,
    '==': op.eq, '!=': op.ne,
    '<': op.ltSigned, '<=': op.leSigned, '>': op.gtSigned, '>=': op.geSigned,
};

function instruction(writer: ByteWriter, opcode: number, immediate?: number) {
    writer.byte(opcode);
    if (immediate !== undefined) writer.unsigned(immediate);
}

function constant(writer: ByteWriter, value: number) {
    writer.byte(op.i32Const);
    writer.signed(value);
}

/** Emit an expression inline for one of the eight pixels in a host span. */
function emitExpression(writer: ByteWriter, expression: Expression, xOffset: number) {
    switch (expression.kind) {
        case 'constant':
            constant(writer, expression.value);
            return;
        case 'variable':
            if (expression.name === 'x') {
                instruction(writer, op.localGet, 1);
                if (xOffset !== 0) {
                    constant(writer, xOffset);
                    writer.byte(op.add);
                }
            } else if (expression.name === 'y') {
                instruction(writer, op.localGet, 2);
            } else if (expression.name === 'time') {
                instruction(writer, op.globalGet, 0);
            } else if (expression.name === 'dt') {
                instruction(writer, op.localGet, 0);
            } else {
                instruction(writer, op.localGet, 4 + Number(expression.name.slice(1)));
            }
            return;
        case 'unary':
            if (expression.operator === '+') {
                emitExpression(writer, expression.operand, xOffset);
            } else if (expression.operator === '-') {
                constant(writer, 0);
                emitExpression(writer, expression.operand, xOffset);
                writer.byte(op.subtract);
            } else if (expression.operator === '~') {
                emitExpression(writer, expression.operand, xOffset);
                constant(writer, -1);
                writer.byte(op.xor);
            } else {
                emitExpression(writer, expression.operand, xOffset);
                writer.byte(op.eqz);
            }
            return;
        case 'binary':
            emitExpression(writer, expression.left, xOffset);
            emitExpression(writer, expression.right, xOffset);
            writer.byte(BINARY_OPCODE[expression.operator]);
            return;
        case 'conditional':
            emitExpression(writer, expression.condition, xOffset);
            writer.byte(op.if);
            writer.byte(I32);
            emitExpression(writer, expression.whenTrue, xOffset);
            writer.byte(op.else);
            emitExpression(writer, expression.whenFalse, xOffset);
            writer.byte(op.end);
            return;
    }
}

function emitColor(writer: ByteWriter, program: Program, xOffset: number) {
    emitExpression(writer, program.red, xOffset);
    constant(writer, 255);
    writer.byte(op.and);
    constant(writer, 16);
    writer.byte(op.shiftLeft);

    emitExpression(writer, program.green, xOffset);
    constant(writer, 255);
    writer.byte(op.and);
    constant(writer, 8);
    writer.byte(op.shiftLeft);
    writer.byte(op.or);

    emitExpression(writer, program.blue, xOffset);
    constant(writer, 255);
    writer.byte(op.and);
    writer.byte(op.or);
}

function functionType(parameters: number, results: number): Uint8Array {
    const writer = new ByteWriter();
    writer.byte(0x60);
    writer.unsigned(parameters);
    for (let index = 0; index < parameters; ++index) writer.byte(I32);
    writer.unsigned(results);
    for (let index = 0; index < results; ++index) writer.byte(I32);
    return writer.finish();
}

function section(module: ByteWriter, id: number, payload: ByteWriter) {
    module.byte(id);
    module.unsigned(payload.values.length);
    module.append(payload.values);
}

function emitModule(program: Program): Uint8Array {
    const module = new ByteWriter();
    module.append([0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00]);

    const types = new ByteWriter();
    types.unsigned(4);
    types.append(functionType(1, 1)); // param_u32(i32) -> i32
    types.append(functionType(9, 0)); // set_span8(first, color0..7)
    types.append(functionType(0, 0)); // rgbx_init()
    types.append(functionType(1, 0)); // rgbx_tick(dt)
    section(module, 1, types);

    const imports = new ByteWriter();
    imports.unsigned(2);
    imports.string('rgbx_v2');
    imports.string('param_u32');
    imports.byte(0x00);
    imports.unsigned(0);
    imports.string('rgbx_v2');
    imports.string('set_span8');
    imports.byte(0x00);
    imports.unsigned(1);
    section(module, 2, imports);

    const functions = new ByteWriter();
    functions.unsigned(2);
    functions.unsigned(2);
    functions.unsigned(3);
    section(module, 3, functions);

    // One scalar global holds accumulated time. The module has no memory.
    const globals = new ByteWriter();
    globals.unsigned(1);
    globals.byte(I32);
    globals.byte(0x01);
    constant(globals, 0);
    globals.byte(op.end);
    section(module, 6, globals);

    const exports = new ByteWriter();
    exports.unsigned(2);
    exports.string('rgbx_init');
    exports.byte(0x00);
    exports.unsigned(2);
    exports.string('rgbx_tick');
    exports.byte(0x00);
    exports.unsigned(3);
    section(module, 7, exports);

    const initBody = new ByteWriter();
    initBody.unsigned(0);
    constant(initBody, 0);
    instruction(initBody, op.globalSet, 0);
    initBody.byte(op.end);

    const tickBody = new ByteWriter();
    // x, y, first pixel, and p0..p7. Declaring all eight parameter locals
    // keeps output shape stable while remaining below the firmware's limit.
    tickBody.unsigned(1);
    tickBody.unsigned(11);
    tickBody.byte(I32);

    instruction(tickBody, op.globalGet, 0);
    instruction(tickBody, op.localGet, 0);
    tickBody.byte(op.add);
    instruction(tickBody, op.globalSet, 0);

    // Cache each used parameter once per tick. Reading it inside the per-pixel
    // expression would violate the firmware's bounded host-call policy.
    for (const parameter of [...program.usedParameters].sort((left, right) => left - right)) {
        constant(tickBody, parameter);
        instruction(tickBody, op.call, 0);
        instruction(tickBody, op.localSet, 4 + parameter);
    }
    for (const local of [1, 2, 3]) {
        constant(tickBody, 0);
        instruction(tickBody, op.localSet, local);
    }

    // The loop emits exactly 60 ordered host calls. Pixel expressions are
    // duplicated only eight times, eliminating 480 interpreted helper calls.
    tickBody.byte(op.loop);
    tickBody.byte(EMPTY_BLOCK);
    instruction(tickBody, op.localGet, 3);
    for (let xOffset = 0; xOffset < 8; ++xOffset) emitColor(tickBody, program, xOffset);
    instruction(tickBody, op.call, 1);

    instruction(tickBody, op.localGet, 1);
    constant(tickBody, 8);
    tickBody.byte(op.add);
    instruction(tickBody, op.localSet, 1);
    instruction(tickBody, op.localGet, 1);
    constant(tickBody, 40);
    tickBody.byte(op.eq);
    tickBody.byte(op.if);
    tickBody.byte(EMPTY_BLOCK);
    constant(tickBody, 0);
    instruction(tickBody, op.localSet, 1);
    instruction(tickBody, op.localGet, 2);
    constant(tickBody, 1);
    tickBody.byte(op.add);
    instruction(tickBody, op.localSet, 2);
    tickBody.byte(op.end);

    instruction(tickBody, op.localGet, 3);
    constant(tickBody, 8);
    tickBody.byte(op.add);
    instruction(tickBody, op.localSet, 3);
    instruction(tickBody, op.localGet, 3);
    constant(tickBody, 480);
    tickBody.byte(op.ltSigned);
    instruction(tickBody, op.brIf, 0);
    tickBody.byte(op.end);
    tickBody.byte(op.end);

    const code = new ByteWriter();
    code.unsigned(2);
    code.unsigned(initBody.values.length);
    code.append(initBody.values);
    code.unsigned(tickBody.values.length);
    code.append(tickBody.values);
    section(module, 10, code);
    return module.finish();
}

export function compileRgbScript(source: string): RgbScriptCompileResult {
    const sourceBytes = utf8Bytes(source).byteLength;
    if (sourceBytes > RGBSCRIPT_MAX_SOURCE_BYTES) {
        throw new RgbScriptCompileError(
            `Source exceeds ${RGBSCRIPT_MAX_SOURCE_BYTES} bytes`,
            1,
            1
        );
    }
    const program = new Parser(new Lexer(source)).parse();
    const wasm = emitModule(program);
    if (wasm.byteLength > RGBSCRIPT_MAX_WASM_BYTES) {
        throw new RgbScriptCompileError(
            `Compiled module exceeds ${RGBSCRIPT_MAX_WASM_BYTES} bytes`,
            1,
            1
        );
    }
    return {
        wasm,
        usedParameters: [...program.usedParameters].sort((left, right) => left - right),
        sourceLanguage: RGBSCRIPT_LANGUAGE,
        compilerVersion: RGBSCRIPT_VERSION,
    };
}

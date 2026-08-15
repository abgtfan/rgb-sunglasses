import {
    compileRgbScript,
    RgbScriptCompileError,
    RGBSCRIPT_LANGUAGE,
    RGBSCRIPT_MAX_SOURCE_BYTES,
    RGBSCRIPT_MAX_WASM_BYTES,
    RGBSCRIPT_VERSION,
} from '@/services/rgbscript-compiler';

const SOURCE = `
// RGBScript v0 runs entirely on the phone.
red = (x * 7 + time / 8) & 255;
green = (y * 23 + time / 12) & 255;
blue = ((x + y) * 11 + time / 16) & 255;
`;

type TickExports = {
    rgbx_init(): void;
    rgbx_tick(dt: number): void;
};

function sectionIds(bytes: Uint8Array): number[] {
    const ids: number[] = [];
    let cursor = 8;
    function readUnsigned() {
        let value = 0;
        let shift = 0;
        for (;;) {
            const byte = bytes[cursor++];
            value |= (byte & 0x7f) << shift;
            if ((byte & 0x80) === 0) return value;
            shift += 7;
        }
    }
    while (cursor < bytes.length) {
        ids.push(bytes[cursor++]);
        const size = readUnsigned();
        cursor += size;
    }
    return ids;
}

async function instantiate(source: string, parameter = 0) {
    const spans: number[][] = [];
    let parameterCalls = 0;
    const compiled = compileRgbScript(source);
    const module = await WebAssembly.compile(compiled.wasm.slice().buffer as ArrayBuffer);
    const instance = await WebAssembly.instantiate(module, {
        rgbx_v2: {
            param_u32(index: number) {
                ++parameterCalls;
                expect(index).toBe(0);
                return parameter;
            },
            set_span8(...values: number[]) {
                spans.push(values.map(value => value >>> 0));
            },
        },
    });
    return {
        compiled,
        exports: instance.exports as unknown as TickExports,
        spans,
        parameterCalls: () => parameterCalls,
    };
}

describe('RGBScript phone-local compiler', () => {
    it('emits deterministic, memoryless RGBX v2 Wasm', () => {
        const first = compileRgbScript(SOURCE);
        const second = compileRgbScript(SOURCE);
        expect(first.wasm).toEqual(second.wasm);
        expect(first.wasm.byteLength).toBeLessThan(2048);
        expect(first.sourceLanguage).toBe(RGBSCRIPT_LANGUAGE);
        expect(first.compilerVersion).toBe(RGBSCRIPT_VERSION);

        const module = new WebAssembly.Module(first.wasm.slice().buffer as ArrayBuffer);
        expect(WebAssembly.Module.imports(module)).toEqual([
            { kind: 'function', module: 'rgbx_v2', name: 'param_u32' },
            { kind: 'function', module: 'rgbx_v2', name: 'set_span8' },
        ]);
        expect(WebAssembly.Module.exports(module)).toEqual([
            { kind: 'function', name: 'rgbx_init' },
            { kind: 'function', name: 'rgbx_tick' },
        ]);
        expect(sectionIds(first.wasm)).toEqual([1, 2, 3, 6, 7, 10]);
    });

    it('renders exactly sixty ordered spans with accumulated time', async () => {
        const runtime = await instantiate(SOURCE);
        runtime.exports.rgbx_init();
        runtime.exports.rgbx_tick(16);

        expect(runtime.spans).toHaveLength(60);
        expect(runtime.spans.map(span => span[0])).toEqual(
            Array.from({ length: 60 }, (_, index) => index * 8)
        );
        expect(runtime.spans[0][1]).toBe(0x020101);
        expect(runtime.spans[0][8]).toBe(0x33014e);
        expect(runtime.spans[5][1]).toBe(0x02180c);

        runtime.spans.length = 0;
        runtime.exports.rgbx_tick(8);
        expect(runtime.spans[0][1]).toBe(0x030201);
    });

    it('loads a referenced parameter once per tick instead of once per pixel', async () => {
        const runtime = await instantiate(
            'red = p0; green = x < 20 ? p0 : 0; blue = y == 0 ? 255 : 0;',
            0x5a
        );
        expect(runtime.compiled.usedParameters).toEqual([0]);
        runtime.exports.rgbx_init();
        runtime.exports.rgbx_tick(10);
        expect(runtime.parameterCalls()).toBe(1);
        expect(runtime.spans[0][1]).toBe(0x5a5aff);
        expect(runtime.spans[2][4]).toBe(0x5a5aff);
        expect(runtime.spans[2][5]).toBe(0x5a00ff);
    });

    it('evaluates only the selected conditional branch', async () => {
        const runtime = await instantiate(
            'red = x == 0 ? 255 : 20 / x; green = 0; blue = 0;'
        );
        runtime.exports.rgbx_init();
        expect(() => runtime.exports.rgbx_tick(10)).not.toThrow();
        expect(runtime.spans[0][1]).toBe(0xff0000);
        expect(runtime.spans[0][2]).toBe(0x140000);
    });

    it('rejects authoring input that exceeds compiler or firmware bounds', () => {
        expect(() => compileRgbScript(' '.repeat(RGBSCRIPT_MAX_SOURCE_BYTES + 1))).toThrow(
            `Source exceeds ${RGBSCRIPT_MAX_SOURCE_BYTES} bytes`
        );

        const nested = `${'('.repeat(70)}1${')'.repeat(70)}`;
        expect(() => compileRgbScript(`red = ${nested}; green = 0; blue = 0;`)).toThrow(
            'Expression nesting exceeds 64'
        );

        const expanded = Array.from({ length: 80 }, () => 'x').join(' + ');
        expect(() => compileRgbScript(`red = ${expanded}; green = 0; blue = 0;`)).toThrow(
            `Compiled module exceeds ${RGBSCRIPT_MAX_WASM_BYTES} bytes`
        );
    });

    it.each([
        ['', 'Missing red assignment'],
        ['red = 1; green = 2;', 'Missing blue assignment'],
        ['red = nope; green = 2; blue = 3;', 'Unknown value nope'],
        ['red = 1; red = 2; green = 2; blue = 3;', 'Duplicate red assignment'],
        ['red = 1 green = 2; blue = 3;', 'Expected ;'],
    ])('reports a source location for %p', (source, message) => {
        expect(() => compileRgbScript(source)).toThrow(RgbScriptCompileError);
        expect(() => compileRgbScript(source)).toThrow(message);
        try {
            compileRgbScript(source);
        } catch (error) {
            expect((error as RgbScriptCompileError).line).toBeGreaterThan(0);
            expect((error as RgbScriptCompileError).column).toBeGreaterThan(0);
        }
    });
});

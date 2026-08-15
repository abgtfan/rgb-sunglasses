import { ThemedText } from '@/components/themed-text';
import { AppButton } from '@/components/ui/app-button';
import { Card } from '@/components/ui/card';
import { IconSymbol } from '@/components/ui/icon-symbol';
import { Spacing } from '@/constants/theme';
import { useThemeColors } from '@/hooks/use-theme-color';
import { compileRgbScript, RgbScriptCompileError } from '@/services/rgbscript-compiler';
import { useRouter } from 'expo-router';
import { sha256 } from 'js-sha256';
import React, { useState } from 'react';
import { Platform, Pressable, ScrollView, StyleSheet, TextInput, View } from 'react-native';
import { SafeAreaView } from 'react-native-safe-area-context';

export const DEFAULT_RGBSCRIPT = `// RGBScript v0: integer expressions compiled locally to Wasm.
red = (x * 7 + time / 8) & 255;
green = (y * 23 + time / 12) & 255;
blue = ((x + y) * 11 + time / 16) & 255;
`;

interface SuccessfulBuild {
    kind: 'success';
    bytes: number;
    digest: string;
    parameters: readonly number[];
}

interface FailedBuild {
    kind: 'error';
    message: string;
}

type BuildResult = SuccessfulBuild | FailedBuild | null;

/** First phone-local authoring spike. Packaging, preview, and install follow this compile seam. */
export default function AuthorExtensionScreen() {
    const c = useThemeColors();
    const router = useRouter();
    const [source, setSource] = useState(DEFAULT_RGBSCRIPT);
    const [result, setResult] = useState<BuildResult>(null);

    function compile() {
        try {
            const output = compileRgbScript(source);
            setResult({
                kind: 'success',
                bytes: output.wasm.byteLength,
                digest: sha256.hex(output.wasm),
                parameters: output.usedParameters,
            });
        } catch (error) {
            setResult({
                kind: 'error',
                message: error instanceof RgbScriptCompileError
                    ? error.message
                    : `Compiler failure: ${String(error)}`,
            });
        }
    }

    return (
        <SafeAreaView style={[styles.container, { backgroundColor: c.background }]} edges={['top']}>
            <View style={styles.header}>
                <Pressable
                    onPress={() => router.back()}
                    accessibilityRole="button"
                    accessibilityLabel="Back"
                    hitSlop={8}
                    style={styles.backButton}>
                    <IconSymbol name="chevron.left" size={22} color={c.primary} />
                    <ThemedText style={{ color: c.primary }}>Back</ThemedText>
                </Pressable>
            </View>
            <ScrollView contentContainerStyle={styles.content} keyboardShouldPersistTaps="handled">
                <ThemedText type="title">Author effect</ThemedText>
                <ThemedText type="caption">
                    RGBScript v0 compiles entirely on this phone into deterministic, memoryless
                    RGBX v2 WebAssembly. No source is uploaded.
                </ThemedText>

                <Card style={styles.card}>
                    <ThemedText type="overline">Source</ThemedText>
                    <TextInput
                        testID="rgbscript-source"
                        value={source}
                        onChangeText={value => {
                            setSource(value);
                            setResult(null);
                        }}
                        multiline
                        autoCapitalize="none"
                        autoCorrect={false}
                        spellCheck={false}
                        textAlignVertical="top"
                        accessibilityLabel="RGBScript source"
                        style={[
                            styles.editor,
                            { color: c.textPrimary, borderColor: c.border, backgroundColor: c.surfaceAlt },
                        ]}
                    />
                    <ThemedText type="caption">
                        Assign red, green, and blue. Use integer literals, x, y, time, dt, p0..p7,
                        arithmetic, bitwise operators, comparisons, and the conditional operator.
                    </ThemedText>
                    <AppButton testID="rgbscript-compile" title="Compile to Wasm" onPress={compile} />
                </Card>

                {result?.kind === 'success' && (
                    <Card testID="rgbscript-success" style={[styles.card, { borderColor: c.success }]}>
                        <ThemedText type="overline" style={{ color: c.success }}>Build succeeded</ThemedText>
                        <ThemedText>{result.bytes} byte memoryless Wasm module</ThemedText>
                        <ThemedText type="caption">
                            Parameters: {result.parameters.length > 0
                                ? result.parameters.map(index => `p${index}`).join(', ')
                                : 'none'}
                        </ThemedText>
                        <ThemedText type="caption" selectable style={styles.digest}>
                            SHA-256 {result.digest}
                        </ThemedText>
                        <ThemedText type="caption">
                            This prototype stops at Wasm. The next slice wraps these exact bytes in
                            an RGBX manifest, previews them, and uses the existing verified uploader.
                        </ThemedText>
                    </Card>
                )}

                {result?.kind === 'error' && (
                    <Card testID="rgbscript-error" style={[styles.card, { borderColor: c.danger }]}>
                        <ThemedText type="overline" style={{ color: c.danger }}>Compile failed</ThemedText>
                        <ThemedText type="caption" selectable style={{ color: c.danger }}>
                            {result.message}
                        </ThemedText>
                    </Card>
                )}
            </ScrollView>
        </SafeAreaView>
    );
}

const styles = StyleSheet.create({
    container: { flex: 1 },
    header: {
        flexDirection: 'row',
        alignItems: 'center',
        paddingHorizontal: Spacing.md,
        paddingVertical: Spacing.sm,
    },
    backButton: { flexDirection: 'row', alignItems: 'center' },
    content: { padding: Spacing.md, gap: Spacing.md },
    card: { gap: Spacing.sm },
    editor: {
        minHeight: 220,
        borderWidth: StyleSheet.hairlineWidth,
        borderRadius: 8,
        padding: Spacing.sm,
        fontFamily: Platform.select({ ios: 'Menlo', android: 'monospace', default: 'monospace' }),
        fontSize: 13,
        lineHeight: 19,
    },
    digest: { fontFamily: Platform.select({ ios: 'Menlo', android: 'monospace', default: 'monospace' }) },
});

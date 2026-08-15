import AuthorExtensionScreen from '@/app/firmware-update/author-extension';
import { fireEvent, render } from '@testing-library/react-native';
import React from 'react';

describe('RGBScript authoring screen', () => {
    it('compiles the starter effect locally and reports the artifact identity', () => {
        const view = render(<AuthorExtensionScreen />);
        fireEvent.press(view.getByTestId('rgbscript-compile'));

        expect(view.getByTestId('rgbscript-success')).toBeTruthy();
        expect(view.getByText(/byte memoryless Wasm module/)).toBeTruthy();
        expect(view.getByText(/SHA-256 [0-9a-f]{64}/)).toBeTruthy();
        expect(view.getByText('Parameters: none')).toBeTruthy();
    });

    it('shows source-located diagnostics instead of retaining a stale build', () => {
        const view = render(<AuthorExtensionScreen />);
        fireEvent.press(view.getByTestId('rgbscript-compile'));
        fireEvent.changeText(view.getByTestId('rgbscript-source'), 'red = nope;');
        expect(view.queryByTestId('rgbscript-success')).toBeNull();

        fireEvent.press(view.getByTestId('rgbscript-compile'));
        expect(view.getByTestId('rgbscript-error')).toBeTruthy();
        expect(view.getByText(/Unknown value nope \(1:7\)/)).toBeTruthy();
    });
});

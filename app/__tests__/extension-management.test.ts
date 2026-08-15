import {
    buildExtensionPicker,
    deviceFileState,
    planExtensionManagement,
} from '@/services/extension-management';
import type { ExtensionSyncEntry } from '@/services/extension-sync';
import type { DeviceFileEntry } from '@/services/mcumgr';

function syncEntry(name: string, status: ExtensionSyncEntry['status']): ExtensionSyncEntry {
    return {
        name,
        path: `/NAND:/ext/${name}`,
        status,
        asset: { id: 1, name, browser_download_url: `https://example.test/${name}`, size: 1 } as any,
        expectedSha256: 'a'.repeat(64),
        deviceSha256: status === 'missing' ? null : 'b'.repeat(64),
    };
}

function deviceFile(name: string, overrides: Partial<DeviceFileEntry> = {}): DeviceFileEntry {
    return { name, onDisk: true, loaded: true, ...overrides };
}

describe('deviceFileState', () => {
    it('names the four boot-scoped states', () => {
        expect(deviceFileState(deviceFile('a.rgbx'))).toBe('installed');
        expect(deviceFileState(deviceFile('a.rgbx', { loaded: false }))).toBe('pending-restart');
        expect(deviceFileState(deviceFile('a.rgbx', { onDisk: false }))).toBe('removed');
        expect(deviceFileState(deviceFile('a.rgbx', { faulted: true }))).toBe('faulted');
    });

    it('ranks removed above faulted for a deleted-but-faulted slot', () => {
        // A retired slot may also carry a stale faulted flag; what the user needs
        // to know is that the file is gone.
        expect(deviceFileState(deviceFile('a.rgbx', { onDisk: false, faulted: true }))).toBe(
            'removed'
        );
    });

    it('reports a retired slot with its file back on disk as pending-restart', () => {
        // Remove-then-reinstall: the firmware refuses to activate the retired
        // slot until the next boot, so "installed" would claim a working
        // extension that silently does nothing.
        expect(
            deviceFileState(deviceFile('a.rgbx', { retired: true }))
        ).toBe('pending-restart');
    });
});

describe('planExtensionManagement', () => {
    it('joins released entries with their device rows by file name', () => {
        const plan = planExtensionManagement(
            [syncEntry('plasma.rgbx', 'up-to-date'), syncEntry('wave.rgbx', 'missing')],
            [deviceFile('plasma.rgbx'), deviceFile('hello.rgbx')]
        );

        expect(plan.listAvailable).toBe(true);
        expect(plan.released.map(r => r.entry.name)).toEqual(['plasma.rgbx', 'wave.rgbx']);
        expect(plan.released[0].device?.name).toBe('plasma.rgbx');
        expect(plan.released[1].device).toBeUndefined();
    });

    it('classifies device files the release does not ship as unmanaged', () => {
        const plan = planExtensionManagement(
            [syncEntry('plasma.rgbx', 'up-to-date')],
            [
                deviceFile('plasma.rgbx'),
                deviceFile('hello.rgbx'),
                deviceFile('ghost.rgbx', { onDisk: false }),
            ]
        );

        expect(plan.unmanaged.map(u => u.device.name)).toEqual(['hello.rgbx', 'ghost.rgbx']);
        expect(plan.unmanaged[0].state).toBe('installed');
        expect(plan.unmanaged[1].state).toBe('removed');
    });

    it('marks the device list unavailable rather than empty on old firmware', () => {
        const plan = planExtensionManagement([syncEntry('plasma.rgbx', 'outdated')], null);

        expect(plan.listAvailable).toBe(false);
        expect(plan.unmanaged).toEqual([]);
        expect(plan.released[0].device).toBeUndefined();
    });

    it('joins case-insensitively, matching FatFs name semantics', () => {
        // A USB copy preserves source casing: `Plasma.rgbx` on disk IS the
        // release's `plasma.rgbx`. An exact-case join reported the same file
        // as both installed and junk-suggested-for-removal.
        const plan = planExtensionManagement(
            [syncEntry('plasma.rgbx', 'up-to-date')],
            [deviceFile('Plasma.rgbx')]
        );

        expect(plan.released[0].device?.name).toBe('Plasma.rgbx');
        expect(plan.unmanaged).toEqual([]);
    });

    it('dedupes device entries that differ only by case', () => {
        const plan = planExtensionManagement(
            [],
            [deviceFile('hello.rgbx'), deviceFile('HELLO.rgbx')]
        );
        expect(plan.unmanaged.map(u => u.device.name)).toEqual(['hello.rgbx']);
    });

    it('suppresses all unmanaged rows when the release is unknown', () => {
        // A failed GitHub lookup yields an empty asset list — which must read
        // as "unknown", never "the release ships nothing": otherwise every
        // installed extension gets a removal suggestion.
        const plan = planExtensionManagement([], [deviceFile('plasma.rgbx')], false);

        expect(plan.releaseKnown).toBe(false);
        expect(plan.unmanaged).toEqual([]);
        // The device list itself is still available (LIST worked).
        expect(plan.listAvailable).toBe(true);
    });
});

describe('buildExtensionPicker preselection rules', () => {
    it('preselects updates and repairs, never installs', () => {
        const items = buildExtensionPicker(
            planExtensionManagement(
                [
                    syncEntry('current.rgbx', 'up-to-date'),
                    syncEntry('old.rgbx', 'outdated'),
                    syncEntry('broken.rgbx', 'unreadable'),
                    syncEntry('new.rgbx', 'missing'),
                ],
                []
            )
        );

        expect(items).toEqual([
            expect.objectContaining({ name: 'old.rgbx', action: 'update', preselected: true }),
            expect.objectContaining({ name: 'broken.rgbx', action: 'repair', preselected: true }),
            expect.objectContaining({ name: 'new.rgbx', action: 'install', preselected: false }),
        ]);
        // Up-to-date extensions offer nothing — there is no bulk re-install.
        expect(items.find(i => i.name === 'current.rgbx')).toBeUndefined();
    });

    it('suggests removal of not-in-release files by highlight, never by pre-tick', () => {
        const items = buildExtensionPicker(
            planExtensionManagement([], [deviceFile('hello.rgbx', { displayName: 'Hello' })])
        );

        expect(items).toEqual([
            expect.objectContaining({
                name: 'hello.rgbx',
                action: 'remove',
                preselected: false,
                highlighted: true,
            }),
        ]);
    });

    it('offers nothing for a file already removed this boot', () => {
        // The slot ghost has no file left to delete; the restart the picker
        // precedes already frees it.
        const items = buildExtensionPicker(
            planExtensionManagement([], [deviceFile('hello.rgbx', { onDisk: false })])
        );
        expect(items).toEqual([]);
    });

    it('builds no remove items when the device list is unavailable', () => {
        const items = buildExtensionPicker(
            planExtensionManagement([syncEntry('old.rgbx', 'outdated')], null)
        );
        expect(items.map(i => i.action)).toEqual(['update']);
    });
});

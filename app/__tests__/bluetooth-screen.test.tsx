import React from 'react';
import { act, render, waitFor } from '@testing-library/react-native';
import * as ExpoRouter from 'expo-router';

import BluetoothScreen from '@/app/(tabs)/bluetooth';
import * as BluetoothContext from '@/context/bluetooth-context';
import * as BleHook from '@/hooks/ble-manager';

jest.mock('@/components/bluetooth-device-list-item', () => {
  const React = require('react');
  const { Text } = require('react-native');
  return function MockBluetoothDeviceListItem({
    deviceName,
    macAddress,
  }: {
    deviceName: string;
    macAddress: string;
  }) {
    return <Text>{`${deviceName}|${macAddress}`}</Text>;
  };
});

describe('BluetoothScreen', () => {
  let focusCallback: (() => void | (() => void)) | null = null;
  let focusCleanup: (() => void) | null = null;

  function runFocusEffect(): void | (() => void) {
    const result = focusCallback?.();
    focusCleanup = typeof result === 'function' ? result : null;
    if (!focusCleanup) return undefined;
    return () => {
      const cleanup = focusCleanup;
      focusCleanup = null;
      cleanup?.();
    };
  }

  beforeEach(() => {
    // bleManager is a module-level singleton (see jest.setup.ts's
    // react-native-ble-plx mock) shared across every test in this file -
    // restoreAllMocks() (afterEach, below) only reverts jest.spyOn overrides,
    // it does not clear a jest.fn()'s accumulated .mock.calls, so without this
    // a later test's toHaveBeenCalledTimes() assertion would count calls left
    // over from earlier tests too.
    jest.clearAllMocks();
    jest.spyOn(console, 'log').mockImplementation(() => {});
    focusCallback = null;
    focusCleanup = null;
    jest.spyOn(ExpoRouter, 'useFocusEffect').mockImplementation((cb: () => void | (() => void)) => {
      focusCallback = cb;
      return undefined as any;
    });
  });

  afterEach(() => {
    act(() => {
      const cleanup = focusCleanup;
      focusCleanup = null;
      cleanup?.();
    });
    jest.restoreAllMocks();
  });

  it('scans, filters RGB devices, and de-duplicates results from scan and connected list', async () => {
    const setIsScanning = jest.fn();
    jest.spyOn(BluetoothContext, 'useBluetooth').mockReturnValue({
      isScanning: false,
      setIsScanning,
    } as any);

    jest.spyOn(BleHook, 'requestPermissions').mockResolvedValue(true);
    const startScanMock = BleHook.bleManager.startDeviceScan as jest.Mock;
    startScanMock.mockImplementation((_filters, _options, callback) => {
      callback(null, { localName: 'RGB Sunglasses A', id: 'id-1' });
      callback(null, { localName: 'RGB Sunglasses A', id: 'id-1' }); // duplicate
      callback(null, { localName: 'Other Device', id: 'id-2' }); // filtered out
    });

    (BleHook.bleManager.connectedDevices as jest.Mock).mockResolvedValue([
      { id: 'id-1', localName: 'RGB Sunglasses A', name: 'RGB Sunglasses A' }, // duplicate
      { id: 'id-3', localName: 'RGB Sunglasses B', name: 'RGB Sunglasses B' },
    ]);

    const { findByText, queryByText } = render(<BluetoothScreen />);
    await act(async () => {
      runFocusEffect();
    });

    expect(await findByText('RGB Sunglasses A|id-1')).toBeTruthy();
    expect(await findByText('RGB Sunglasses B|id-3')).toBeTruthy();
    expect(queryByText('Other Device|id-2')).toBeNull();

    await waitFor(() => {
      expect(startScanMock).toHaveBeenCalled();
      expect(BleHook.bleManager.connectedDevices).toHaveBeenCalledWith([
        '12345678-1234-5678-0001-56789abc0000',
      ]);
    });
    expect(setIsScanning).toHaveBeenCalledWith(true);
  });

  it('scans in LowLatency mode (not the LowPower default that misses late advertisers)', async () => {
    jest.spyOn(BluetoothContext, 'useBluetooth').mockReturnValue({
      isScanning: false,
      setIsScanning: jest.fn(),
    } as any);
    jest.spyOn(BleHook, 'requestPermissions').mockResolvedValue(true);
    const startScanMock = BleHook.bleManager.startDeviceScan as jest.Mock;
    startScanMock.mockImplementation(() => undefined);
    (BleHook.bleManager.connectedDevices as jest.Mock).mockResolvedValue([]);

    render(<BluetoothScreen />);
    await act(async () => {
      runFocusEffect();
    });

    await waitFor(() => expect(startScanMock).toHaveBeenCalled());
    // 2nd arg is the ScanOptions; LowLatency = 2 (ScanMode.LowLatency).
    expect(startScanMock.mock.calls[0][1]).toEqual({ scanMode: 2 });
  });

  it('periodically restarts the scan to defeat Android scan-report de-dup', async () => {
    jest.useFakeTimers();
    try {
      jest.spyOn(BluetoothContext, 'useBluetooth').mockReturnValue({
        isScanning: true,
        setIsScanning: jest.fn(),
      } as any);
      jest.spyOn(BleHook, 'requestPermissions').mockResolvedValue(true);
      const startScanMock = BleHook.bleManager.startDeviceScan as jest.Mock;
      startScanMock.mockImplementation(() => undefined);
      const stopScanMock = BleHook.bleManager.stopDeviceScan as jest.Mock;
      (BleHook.bleManager.connectedDevices as jest.Mock).mockResolvedValue([]);

      render(<BluetoothScreen />);
      await act(async () => {
        runFocusEffect();
      });

      const startsAfterInitial = startScanMock.mock.calls.length; // initial scan (1)
      const stopsAfterInitial = stopScanMock.mock.calls.length;

      // One rescan interval later, the scan is stop+restarted (no focus change).
      act(() => {
        jest.advanceTimersByTime(11000); // > RESCAN_INTERVAL_MS (10s)
      });

      expect(startScanMock.mock.calls.length).toBeGreaterThan(startsAfterInitial);
      expect(stopScanMock.mock.calls.length).toBeGreaterThan(stopsAfterInitial);
    } finally {
      jest.useRealTimers();
    }
  });

  it('prunes a device that stops advertising after the TTL, keeps one that keeps advertising', async () => {
    jest.useFakeTimers();
    try {
      jest.spyOn(BluetoothContext, 'useBluetooth').mockReturnValue({
        isScanning: true,
        setIsScanning: jest.fn(),
      } as any);
      jest.spyOn(BleHook, 'requestPermissions').mockResolvedValue(true);
      // Capture the scan callback WITHOUT auto-reporting, so the test fully controls which
      // device is "re-advertised" (the periodic rescan re-registers the callback, so an
      // auto-reporting mock would refresh every device and nothing would ever prune).
      let scanCb: ((error: unknown, device: unknown) => void) | null = null;
      (BleHook.bleManager.startDeviceScan as jest.Mock).mockImplementation((_f, _o, cb) => {
        scanCb = cb;
      });
      (BleHook.bleManager.connectedDevices as jest.Mock).mockResolvedValue([]);

      const { queryByText } = render(<BluetoothScreen />);
      await act(async () => {
        runFocusEffect();
      });

      // Both discovered at t=0.
      act(() => {
        scanCb?.(null, { localName: 'RGB Sunglasses Stays', id: 'stays' });
        scanCb?.(null, { localName: 'RGB Sunglasses Goes', id: 'goes' });
      });
      expect(queryByText('RGB Sunglasses Stays|stays')).toBeTruthy();
      expect(queryByText('RGB Sunglasses Goes|goes')).toBeTruthy();

      // Advance well past DEVICE_TTL_MS (25s), re-advertising ONLY 'stays' each step so its
      // lastSeen stays fresh; 'goes' is never re-reported and its lastSeen stays at t=0.
      for (let i = 0; i < 6; i++) {
        act(() => {
          scanCb?.(null, { localName: 'RGB Sunglasses Stays', id: 'stays' });
          jest.advanceTimersByTime(6000); // 6 x 6s = 36s (> 25s TTL); prune fires each 2s
        });
      }

      // 'goes' aged out; 'stays' kept because it kept advertising.
      expect(queryByText('RGB Sunglasses Goes|goes')).toBeNull();
      expect(queryByText('RGB Sunglasses Stays|stays')).toBeTruthy();
    } finally {
      jest.useRealTimers();
    }
  });

  it('keeps the connecting/pairing device even after it stops advertising, still prunes others (issue #158)', async () => {
    jest.useFakeTimers();
    try {
      // A board being paired stops advertising the moment its LE link comes up, so its lastSeen
      // freezes for the whole pairing+discovery phase. connectingDevice pins it so the prune timer
      // can't age it out mid-pair (which used to unmount its in-progress "Querying characteristics"
      // row and make the pair look failed). A different device that stops advertising still prunes.
      jest.spyOn(BluetoothContext, 'useBluetooth').mockReturnValue({
        isScanning: true,
        setIsScanning: jest.fn(),
        connectingDevice: { mac: 'pairing', name: 'RGB Sunglasses Pairing' },
      } as any);
      jest.spyOn(BleHook, 'requestPermissions').mockResolvedValue(true);
      // Capture the scan callback without auto-reporting, so nothing is re-advertised on its own.
      let scanCb: ((error: unknown, device: unknown) => void) | null = null;
      (BleHook.bleManager.startDeviceScan as jest.Mock).mockImplementation((_f, _o, cb) => {
        scanCb = cb;
      });
      (BleHook.bleManager.connectedDevices as jest.Mock).mockResolvedValue([]);

      const { queryByText } = render(<BluetoothScreen />);
      await act(async () => {
        runFocusEffect();
      });

      // Both seen once at t=0 (their last advertisement); neither is re-reported after.
      act(() => {
        scanCb?.(null, { localName: 'RGB Sunglasses Pairing', id: 'pairing' });
        scanCb?.(null, { localName: 'RGB Sunglasses Other', id: 'other' });
      });
      expect(queryByText('RGB Sunglasses Pairing|pairing')).toBeTruthy();
      expect(queryByText('RGB Sunglasses Other|other')).toBeTruthy();

      // Advance well past DEVICE_TTL_MS (25s) without re-advertising either.
      act(() => {
        jest.advanceTimersByTime(40000);
      });

      // The connecting device is pinned and stays; the other one ages out normally.
      expect(queryByText('RGB Sunglasses Pairing|pairing')).toBeTruthy();
      expect(queryByText('RGB Sunglasses Other|other')).toBeNull();
    } finally {
      jest.useRealTimers();
    }
  });

  it('keeps the connected device after it stops advertising, still prunes others', async () => {
    jest.useFakeTimers();
    try {
      // A connected board stops advertising the moment its LE link comes up, so its lastSeen
      // freezes. selectedDevice pins it so the prune timer can't age it out - otherwise the
      // connected row vanishes from the Connect list until a re-focus re-runs the
      // connectedDevices() query (the bug). A different device that stops advertising still prunes.
      jest.spyOn(BluetoothContext, 'useBluetooth').mockReturnValue({
        isScanning: true,
        setIsScanning: jest.fn(),
        selectedDevice: { mac: 'connected', name: 'RGB Sunglasses Connected' },
      } as any);
      jest.spyOn(BleHook, 'requestPermissions').mockResolvedValue(true);
      // Capture the scan callback without auto-reporting, so nothing is re-advertised on its own.
      let scanCb: ((error: unknown, device: unknown) => void) | null = null;
      (BleHook.bleManager.startDeviceScan as jest.Mock).mockImplementation((_f, _o, cb) => {
        scanCb = cb;
      });
      (BleHook.bleManager.connectedDevices as jest.Mock).mockResolvedValue([]);

      const { queryByText } = render(<BluetoothScreen />);
      await act(async () => {
        runFocusEffect();
      });

      // Both seen once at t=0 (their last advertisement); neither is re-reported after.
      act(() => {
        scanCb?.(null, { localName: 'RGB Sunglasses Connected', id: 'connected' });
        scanCb?.(null, { localName: 'RGB Sunglasses Other', id: 'other' });
      });
      expect(queryByText('RGB Sunglasses Connected|connected')).toBeTruthy();
      expect(queryByText('RGB Sunglasses Other|other')).toBeTruthy();

      // Advance well past DEVICE_TTL_MS (25s) without re-advertising either.
      act(() => {
        jest.advanceTimersByTime(40000);
      });

      // The connected device is pinned and stays; the other one ages out normally.
      expect(queryByText('RGB Sunglasses Connected|connected')).toBeTruthy();
      expect(queryByText('RGB Sunglasses Other|other')).toBeNull();
    } finally {
      jest.useRealTimers();
    }
  });

  it('renders the connected device even when it never appears in scan results', async () => {
    // Cold-launch / async-restoration case: selectedDevice is set but the connected board is
    // not advertising and the connectedDevices() OS query returns nothing for it, so it is
    // absent from the scan-derived `devices`. The render-time union must still show its row.
    jest.spyOn(BluetoothContext, 'useBluetooth').mockReturnValue({
      isScanning: false,
      setIsScanning: jest.fn(),
      selectedDevice: { mac: 'connected', name: 'RGB Sunglasses Connected' },
    } as any);

    jest.spyOn(BleHook, 'requestPermissions').mockResolvedValue(true);
    // Scan reports only an unrelated device; the connected board never advertises.
    (BleHook.bleManager.startDeviceScan as jest.Mock).mockImplementation((_f, _o, cb) => {
      cb(null, { localName: 'RGB Sunglasses Other', id: 'other' });
    });
    (BleHook.bleManager.connectedDevices as jest.Mock).mockResolvedValue([]);

    const { findByText } = render(<BluetoothScreen />);
    await act(async () => {
      runFocusEffect();
    });

    // The connected row is present purely from the selectedDevice union.
    expect(await findByText('RGB Sunglasses Connected|connected')).toBeTruthy();
    expect(await findByText('RGB Sunglasses Other|other')).toBeTruthy();
  });

  it('stops scanning on focus cleanup', async () => {
    const setIsScanning = jest.fn();
    jest.spyOn(BluetoothContext, 'useBluetooth').mockReturnValue({
      isScanning: false,
      setIsScanning,
    } as any);

    jest.spyOn(BleHook, 'requestPermissions').mockResolvedValue(true);
    (BleHook.bleManager.startDeviceScan as jest.Mock).mockImplementation(() => undefined);
    (BleHook.bleManager.connectedDevices as jest.Mock).mockResolvedValue([]);

    render(<BluetoothScreen />);

    let cleanup: (() => void) | void;
    await act(async () => {
      cleanup = runFocusEffect();
    });
    await act(async () => {
      cleanup?.();
    });

    // 2 calls: startBluetoothScan's own defensive stopDeviceScan() (disposes
    // any scan orphaned by a prior focus-effect race, see bluetooth.tsx) plus
    // the one from this cleanup itself.
    await waitFor(() => {
      expect(BleHook.bleManager.stopDeviceScan).toHaveBeenCalledTimes(2);
    });
    expect(setIsScanning).toHaveBeenCalledWith(false);
  });

  it('stops the scan flow gracefully when permission request resolves false', async () => {
    const setIsScanning = jest.fn();
    jest.spyOn(BluetoothContext, 'useBluetooth').mockReturnValue({
      isScanning: false,
      setIsScanning,
    } as any);

    jest.spyOn(BleHook, 'requestPermissions').mockResolvedValue(false);
    (BleHook.bleManager.startDeviceScan as jest.Mock).mockImplementation(() => undefined);
    (BleHook.bleManager.connectedDevices as jest.Mock).mockResolvedValue([]);

    render(<BluetoothScreen />);
    await act(async () => {
      runFocusEffect();
    });

    // Permission denial hits startBluetoothScan's early return - it must never
    // reach the real bleManager.startDeviceScan() call, just stop cleanly.
    await waitFor(() => {
      expect(setIsScanning).toHaveBeenCalledWith(false);
    });
    expect(BleHook.bleManager.startDeviceScan).not.toHaveBeenCalled();
  });

  it('highlights the connected device row, not other rows (issue #211)', async () => {
    jest.spyOn(BluetoothContext, 'useBluetooth').mockReturnValue({
      isScanning: false,
      setIsScanning: jest.fn(),
      selectedDevice: { mac: 'id-1' },
    } as any);

    jest.spyOn(BleHook, 'requestPermissions').mockResolvedValue(true);
    (BleHook.bleManager.startDeviceScan as jest.Mock).mockImplementation((_filters, _options, callback) => {
      callback(null, { localName: 'RGB Sunglasses A', id: 'id-1' });
      callback(null, { localName: 'RGB Sunglasses B', id: 'id-2' });
    });
    (BleHook.bleManager.connectedDevices as jest.Mock).mockResolvedValue([]);

    const { findByText } = render(<BluetoothScreen />);
    await act(async () => {
      runFocusEffect();
    });

    // Walk up from the mocked list item's <Text> to the nearest ancestor whose
    // style is an array - that's the wrapping <Card>'s <View>, since Card
    // composes [styles.card, {...}, padded && styles.padded, style].
    const findCardView = (textInstance: ReturnType<typeof findByText> extends Promise<infer T> ? T : never) => {
      let cur = textInstance.parent;
      while (cur && !Array.isArray(cur.props?.style)) {
        cur = cur.parent;
      }
      return cur;
    };

    const connectedCardView = findCardView(await findByText('RGB Sunglasses A|id-1'));
    const otherCardView = findCardView(await findByText('RGB Sunglasses B|id-2'));

    const highlightMatcher = expect.arrayContaining([
      expect.objectContaining({ borderWidth: 2 }),
    ]);
    expect(connectedCardView?.props.style).toEqual(highlightMatcher);
    expect(otherCardView?.props.style).not.toEqual(highlightMatcher);
  });

  it('shows the animated pulse card for the reconnecting device row', async () => {
    // While a reconnect is pending, the focus effect pins just that device and
    // skips scanning entirely (see the isReconnectPending branch in bluetooth.tsx) -
    // so there's no "other row" to compare against here, unlike the connected case.
    jest.spyOn(BluetoothContext, 'useBluetooth').mockReturnValue({
      isScanning: false,
      setIsScanning: jest.fn(),
      reconnectingDevice: { mac: 'reconnect-mac', name: 'RGB Sunglasses Pairing' },
    } as any);

    jest.spyOn(BleHook, 'requestPermissions').mockResolvedValue(true);
    (BleHook.bleManager.startDeviceScan as jest.Mock).mockImplementation(() => undefined);
    (BleHook.bleManager.connectedDevices as jest.Mock).mockResolvedValue([]);

    const { findByText, getAllByTestId, unmount } = render(<BluetoothScreen />);
    await act(async () => {
      runFocusEffect();
    });

    await findByText('RGB Sunglasses Pairing|reconnect-mac');

    expect(getAllByTestId('reconnecting-pulse-card')).toHaveLength(1);
    expect(BleHook.bleManager.startDeviceScan).not.toHaveBeenCalled();

    // Deterministically stop ReconnectingPulseCard's Animated.loop()s (its cleanup
    // runs on unmount) before the test ends, instead of letting RNTL's automatic
    // afterEach cleanup race a queued animation timer outside any act() call.
    await act(async () => {
      unmount();
    });
  });

  // Issue #136: on iOS first launch, CBCentralManager sits in Unknown while the
  // Bluetooth permission prompt is up, and a scan started then dies with
  // "BluetoothLE is in unknown state" (hardware-verified; the old fixed 2s retry
  // died the same way). The scan must wait for PoweredOn instead.
  it('waits for PoweredOn before scanning when the BLE stack is not ready (issue #136)', async () => {
    const setIsScanning = jest.fn();
    jest.spyOn(BluetoothContext, 'useBluetooth').mockReturnValue({
      isScanning: false,
      setIsScanning,
    } as any);

    jest.spyOn(BleHook, 'requestPermissions').mockResolvedValue(true);

    (BleHook.bleManager.state as jest.Mock).mockResolvedValue('Unknown');
    let stateListener: ((s: string) => void) | null = null;
    const removeSub = jest.fn();
    (BleHook.bleManager.onStateChange as jest.Mock).mockImplementation(
      (listener: (s: string) => void, _emitCurrent: boolean) => {
        stateListener = listener;
        return { remove: removeSub };
      },
    );

    const { unmount } = render(<BluetoothScreen />);
    await act(async () => {
      runFocusEffect();
    });

    // Stack not ready: the scan must NOT have been started, and the gate must be
    // subscribed waiting for a state change. The spinner is dropped while parked
    // (a wait with the radio off can last forever - the empty state is the honest
    // UI), to be re-asserted when the gate opens.
    expect(BleHook.bleManager.startDeviceScan).not.toHaveBeenCalled();
    expect(stateListener).not.toBeNull();
    expect(setIsScanning).toHaveBeenLastCalledWith(false);

    // A non-terminal state keeps waiting (still no scan)...
    await act(async () => {
      stateListener?.('PoweredOff');
    });
    expect(BleHook.bleManager.startDeviceScan).not.toHaveBeenCalled();

    // ...and PoweredOn releases the gate: subscription removed, spinner
    // re-asserted, scan started.
    await act(async () => {
      stateListener?.('PoweredOn');
    });
    expect(removeSub).toHaveBeenCalled();
    expect(setIsScanning).toHaveBeenLastCalledWith(true);
    expect(BleHook.bleManager.startDeviceScan).toHaveBeenCalledTimes(1);

    await act(async () => {
      unmount();
    });
  });

  // Regression for the review finding on the #136 gate: the focus effect used to
  // arm the 10s rescan interval unconditionally, and that interval called
  // registerScanCallback() directly - bypassing the gate and starting an ungated
  // scan while CoreBluetooth was still initializing (first error burning the
  // single retry, later ones killing the scanning state: the dead screen back
  // again for anyone slower than 10s on the permission prompt). Timers must not
  // run while the gate is waiting.
  it('does not let the rescan timer start a scan while the PoweredOn gate is waiting', async () => {
    jest.useFakeTimers();
    try {
      const setIsScanning = jest.fn();
      jest.spyOn(BluetoothContext, 'useBluetooth').mockReturnValue({
        isScanning: false,
        setIsScanning,
      } as any);

      jest.spyOn(BleHook, 'requestPermissions').mockResolvedValue(true);

      (BleHook.bleManager.state as jest.Mock).mockResolvedValue('Unknown');
      let stateListener: ((s: string) => void) | null = null;
      (BleHook.bleManager.onStateChange as jest.Mock).mockImplementation(
        (listener: (s: string) => void) => {
          stateListener = listener;
          return { remove: jest.fn() };
        },
      );

      const { unmount } = render(<BluetoothScreen />);
      await act(async () => {
        runFocusEffect();
      });

      // Well past the 10s rescan interval while still parked: no scan may start.
      await act(async () => {
        jest.advanceTimersByTime(25_000);
      });
      expect(BleHook.bleManager.startDeviceScan).not.toHaveBeenCalled();

      // Gate opens -> scan starts and the timers arm; the next rescan tick
      // restarts the (now legitimately running) scan rather than starting the
      // first one.
      await act(async () => {
        stateListener?.('PoweredOn');
      });
      expect(BleHook.bleManager.startDeviceScan).toHaveBeenCalledTimes(1);
      await act(async () => {
        jest.advanceTimersByTime(10_000);
      });
      expect(BleHook.bleManager.startDeviceScan).toHaveBeenCalledTimes(2);

      await act(async () => {
        unmount();
      });
    } finally {
      jest.useRealTimers();
    }
  });

  it('gives up cleanly instead of waiting forever when Bluetooth is Unauthorized (issue #136)', async () => {
    const setIsScanning = jest.fn();
    jest.spyOn(BluetoothContext, 'useBluetooth').mockReturnValue({
      isScanning: false,
      setIsScanning,
    } as any);

    jest.spyOn(BleHook, 'requestPermissions').mockResolvedValue(true);

    (BleHook.bleManager.state as jest.Mock).mockResolvedValue('Unauthorized');

    const { unmount } = render(<BluetoothScreen />);
    await act(async () => {
      runFocusEffect();
    });

    // Permission denied is terminal: no scan, no state subscription to leak, and
    // the scanning spinner is dropped so the empty state shows.
    expect(BleHook.bleManager.startDeviceScan).not.toHaveBeenCalled();
    expect(BleHook.bleManager.onStateChange).not.toHaveBeenCalled();
    expect(setIsScanning).toHaveBeenLastCalledWith(false);

    await act(async () => {
      unmount();
    });
  });
});

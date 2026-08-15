import {
  base64ToUint8Array,
  createSmpHeader,
  decodeCbor,
  encodeCbor,
  formatHash,
  formatBytes,
  FileMgmtCmd,
  FileMgmtError,
  FsCmd,
  FsMgmtError,
  ImageCmd,
  isSmpGroupError,
  McuMgrClient,
  SmpCommandError,
  parseImageHeader,
  parseSmpHeader,
  SmpGroup,
  SMP_CHARACTERISTIC_UUID,
  SMP_HEADER_SIZE,
  SMP_SERVICE_UUID,
  SmpOp,
  uint8ArrayToBase64,
} from '@/services/mcumgr';

function buildSmpPacket(
  payload: unknown,
  options: {
    op?: SmpOp;
    group?: SmpGroup;
    command?: number;
    sequence?: number;
  } = {}
): Uint8Array {
  const body = encodeCbor(payload);
  const header = createSmpHeader(
    options.op ?? SmpOp.READ_RESPONSE,
    options.group ?? SmpGroup.IMAGE,
    options.command ?? ImageCmd.STATE,
    body.length,
    options.sequence ?? 0
  );
  const packet = new Uint8Array(header.length + body.length);
  packet.set(header);
  packet.set(body, header.length);
  return packet;
}

beforeEach(() => {
  jest.spyOn(console, 'log').mockImplementation(() => {});
  jest.spyOn(console, 'warn').mockImplementation(() => {});
  jest.spyOn(console, 'error').mockImplementation(() => {});
});

afterEach(() => {
  jest.restoreAllMocks();
});

describe('mcumgr helpers', () => {
  it('creates and parses SMP headers', () => {
    const header = createSmpHeader(
      SmpOp.WRITE_REQUEST,
      SmpGroup.IMAGE,
      ImageCmd.UPLOAD,
      123,
      9
    );
    const parsed = parseSmpHeader(header);

    expect(parsed).toEqual({
      op: SmpOp.WRITE_REQUEST,
      version: 1,
      flags: 0,
      length: 123,
      group: SmpGroup.IMAGE,
      sequence: 9,
      command: ImageCmd.UPLOAD,
    });
  });

  it('throws on short SMP headers', () => {
    expect(() => parseSmpHeader(new Uint8Array([0x00, 0x01]))).toThrow(
      'SMP header too short'
    );
  });

  it('encodes and decodes CBOR payloads', () => {
    const data = { hello: 'world', n: 42 };
    const encoded = encodeCbor(data);
    const decoded = decodeCbor(encoded);
    expect(decoded).toEqual(data);
  });

  it('round-trips base64 and byte arrays', () => {
    const bytes = Uint8Array.from([1, 2, 3, 250, 255]);
    const encoded = uint8ArrayToBase64(bytes);
    const decoded = base64ToUint8Array(encoded);
    expect(Array.from(decoded)).toEqual(Array.from(bytes));
  });

  it('parses valid MCUboot image headers', () => {
    const image = new Uint8Array(32);
    const view = new DataView(image.buffer);
    view.setUint32(0, 0x96f3b83d, true);
    view.setUint32(12, 4096, true);
    image[20] = 1;
    image[21] = 2;
    view.setUint16(22, 345, true);
    view.setUint32(24, 6789, true);

    expect(parseImageHeader(image)).toEqual({
      magic: 0x96f3b83d,
      version: '1.2.345+6789',
      imageSize: 4096,
    });
  });

  it('returns null for invalid MCUboot headers', () => {
    const invalidMagic = new Uint8Array(32);
    new DataView(invalidMagic.buffer).setUint32(0, 0x00000000, true);
    expect(parseImageHeader(invalidMagic)).toBeNull();

    const tooShort = new Uint8Array(10);
    expect(parseImageHeader(tooShort)).toBeNull();
  });

  it('formats bytes and hashes', () => {
    expect(formatBytes(500)).toBe('500 B');
    expect(formatBytes(1024)).toBe('1.0 KB');
    expect(formatBytes(1024 * 1024)).toBe('1.00 MB');

    expect(formatHash(undefined)).toBe('N/A');
    expect(formatHash(Uint8Array.from([0, 1, 2, 3, 4, 5, 6, 7, 8]))).toBe(
      '0001020304050607...'
    );
  });
});

describe('McuMgrClient protocol behavior', () => {
  afterEach(() => {
    jest.useRealTimers();
  });

  it('times out when no SMP response is received', async () => {
    jest.useFakeTimers();

    const client = new McuMgrClient({} as never);
    const internal = client as any;
    internal.characteristic = {
      writeWithoutResponse: jest.fn(async () => undefined),
    };

    const requestPromise = internal.sendRequest(
      SmpOp.READ_REQUEST,
      SmpGroup.IMAGE,
      ImageCmd.STATE,
      {},
      25
    );

    const assertion = expect(requestPromise).rejects.toThrow('SMP request timeout');
    await jest.advanceTimersByTimeAsync(30);
    await assertion;
  });

  it('splits outgoing packets into chunks and decodes responses', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    const responsePacket = buildSmpPacket({ images: [] });
    let responded = false;

    const writeWithoutResponse = jest.fn(async () => {
      if (!responded) {
        responded = true;
        internal.handleResponse(responsePacket);
      }
    });

    internal.characteristic = { writeWithoutResponse };
    internal.mtu = 12; // forces chunking in sendRequest

    const result = await internal.sendRequest(
      SmpOp.READ_REQUEST,
      SmpGroup.IMAGE,
      ImageCmd.STATE,
      { payload: 'x'.repeat(200) },
      1000
    );

    expect(result).toEqual({ images: [] });
    expect(writeWithoutResponse.mock.calls.length).toBeGreaterThan(1);
  });

  it('returns empty object for SMP responses with no payload', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    const emptyResponse = createSmpHeader(
      SmpOp.READ_RESPONSE,
      SmpGroup.IMAGE,
      ImageCmd.STATE,
      0,
      0
    );

    internal.characteristic = {
      writeWithoutResponse: jest.fn(async () => {
        internal.handleResponse(emptyResponse);
      }),
    };
    internal.mtu = 120;

    const result = await internal.sendRequest(
      SmpOp.READ_REQUEST,
      SmpGroup.IMAGE,
      ImageCmd.STATE,
      {},
      1000
    );
    expect(result).toEqual({});
  });

  it('throws when sendRequest is used before initialization', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    await expect(
      internal.sendRequest(SmpOp.READ_REQUEST, SmpGroup.IMAGE, ImageCmd.STATE, {})
    ).rejects.toThrow('Client not initialized');
  });

  it('reassembles fragmented responses when first fragment is shorter than header', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    const responsePacket = buildSmpPacket({ images: [{ slot: 1, version: '1.0.0' }] });

    const writeWithoutResponse = jest.fn(async () => {
      internal.handleResponse(responsePacket.slice(0, 4));
      internal.handleResponse(responsePacket.slice(4));
    });

    internal.characteristic = { writeWithoutResponse };
    internal.mtu = 120;

    const result = await internal.sendRequest(
      SmpOp.READ_REQUEST,
      SmpGroup.IMAGE,
      ImageCmd.STATE,
      {},
      1000
    );

    expect(result).toEqual({ images: [{ slot: 1, version: '1.0.0' }] });
  });

  it('cleans up pending responses when destroyed', async () => {
    jest.useFakeTimers();

    const client = new McuMgrClient({} as never);
    const internal = client as any;
    internal.characteristic = {
      writeWithoutResponse: jest.fn(async () => undefined),
    };

    const requestPromise = internal.sendRequest(
      SmpOp.READ_REQUEST,
      SmpGroup.IMAGE,
      ImageCmd.STATE,
      {},
      1000
    );
    // sendRequest() queues onto requestChain (see mcumgr.ts), so the actual SMP exchange (and
    // its responseResolver/responseRejecter setup) starts one microtask later than the call
    // above - flush that before destroying, or destroy() would find nothing pending yet.
    await Promise.resolve();
    client.destroy();

    await expect(requestPromise).rejects.toThrow('Client destroyed');
  });

  it('rejects fast with "Client destroyed" when destroy() runs before the queued request starts', async () => {
    jest.useFakeTimers();

    const client = new McuMgrClient({} as never);
    const internal = client as any;
    internal.characteristic = {
      writeWithoutResponse: jest.fn(async () => undefined),
    };

    const requestPromise = internal.sendRequest(
      SmpOp.READ_REQUEST,
      SmpGroup.IMAGE,
      ImageCmd.STATE,
      {},
      1000
    );
    // Unlike the test above, destroy() here runs in the SAME tick as sendRequest() - i.e.
    // before the queued microtask has run doSendRequest() at all, so responseRejecter is
    // still null and destroy()'s "reject any pending responses" step has nothing to do. This
    // is exactly the gap the isDestroyed checks in sendRequest()/doSendRequest() close - without
    // them this request would instead write to a torn-down characteristic and only fail after
    // the full 1000ms timeout.
    client.destroy();

    await expect(requestPromise).rejects.toThrow('Client destroyed');
    expect(internal.characteristic.writeWithoutResponse).not.toHaveBeenCalled();
  });

  // The two tests below cover the same hazard from both ends: a response that arrives
  // after its own request gave up must not be handed to a LATER request. The DFU flow
  // makes this concrete — a stale `image upload` reply resolving the next chunk's
  // request would advance the offset without the firmware having taken those bytes,
  // silently corrupting the uploaded image rather than failing loudly.
  it('discards a response that arrives with no request pending, without poisoning the next one', async () => {
    jest.useFakeTimers();

    const client = new McuMgrClient({} as never);
    const internal = client as any;
    internal.mtu = 120;

    // A late reply from a request that already timed out: nothing is pending, so the
    // buffer must be left empty. Before the fix it stayed in responseBuffer and the
    // NEXT request's own reply was appended to it, producing a mixed frame.
    internal.handleResponse(buildSmpPacket({ stale: true }));
    expect(internal.responseBuffer).toHaveLength(0);
    expect(internal.expectedLength).toBe(0);

    const freshPacket = buildSmpPacket({ images: [{ slot: 0, version: '9.9.9' }] }, { sequence: 0 });
    internal.characteristic = {
      writeWithoutResponse: jest.fn(async () => { internal.handleResponse(freshPacket); }),
    };

    const result = await internal.sendRequest(
      SmpOp.READ_REQUEST,
      SmpGroup.IMAGE,
      ImageCmd.STATE,
      {},
      1000
    );
    expect(result).toEqual({ images: [{ slot: 0, version: '9.9.9' }] });
  });

  it('discards a response whose sequence number does not match the pending request', async () => {
    jest.useFakeTimers();

    const client = new McuMgrClient({} as never);
    const internal = client as any;
    internal.mtu = 120;
    // The client stamps its first request with sequence 0, so 7 can only be an older
    // exchange's reply arriving late.
    internal.characteristic = {
      writeWithoutResponse: jest.fn(async () => {
        internal.handleResponse(buildSmpPacket({ images: ['stale'] }, { sequence: 7 }));
      }),
    };

    const requestPromise = internal.sendRequest(
      SmpOp.READ_REQUEST,
      SmpGroup.IMAGE,
      ImageCmd.STATE,
      {},
      25
    );

    // The mismatched frame is dropped, so the request runs out its timeout rather than
    // resolving with another exchange's payload.
    const assertion = expect(requestPromise).rejects.toThrow('SMP request timeout');
    await jest.advanceTimersByTimeAsync(30);
    await assertion;
  });
});

describe('McuMgrClient upload behavior', () => {
  it('includes len/image/sha only in first upload packet and reports progress', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    internal.mtu = 80;

    const sendRequestSpy = jest
      .spyOn(internal, 'sendRequest')
      .mockResolvedValueOnce({ off: 16 })
      .mockResolvedValueOnce({ off: 24 });

    const onProgress = jest.fn();
    const imageData = Uint8Array.from({ length: 24 }, (_, i) => i);
    await client.uploadImage(imageData, 2, onProgress);

    expect(sendRequestSpy).toHaveBeenCalledTimes(2);

    // The spy is created on an `any`-typed internal, so the recorded call args
    // come back as `unknown` under newer TS — cast for the assertions below.
    const firstPayload = sendRequestSpy.mock.calls[0][3] as any;
    expect(firstPayload.off).toBe(0);
    expect(firstPayload.len).toBe(24);
    expect(firstPayload.image).toBe(2);
    expect(firstPayload.sha).toBeInstanceOf(Uint8Array);
    expect((firstPayload.sha as Uint8Array).length).toBe(32);

    const secondPayload = sendRequestSpy.mock.calls[1][3] as any;
    expect(secondPayload.off).toBe(16);
    expect(secondPayload.len).toBeUndefined();
    expect(secondPayload.image).toBeUndefined();
    expect(secondPayload.sha).toBeUndefined();

    expect(onProgress).toHaveBeenNthCalledWith(1, 16, 24);
    expect(onProgress).toHaveBeenNthCalledWith(2, 24, 24);
  });

  it('increments by chunk size when response.off is absent', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    internal.mtu = 80; // chunk size = 16

    const sendRequestSpy = jest
      .spyOn(internal, 'sendRequest')
      .mockResolvedValueOnce({})
      .mockResolvedValueOnce({});

    const onProgress = jest.fn();
    await client.uploadImage(new Uint8Array(24), 0, onProgress);

    expect(sendRequestSpy).toHaveBeenCalledTimes(2);
    expect(onProgress).toHaveBeenNthCalledWith(1, 16, 24);
    expect(onProgress).toHaveBeenNthCalledWith(2, 24, 24);
  });

  it('throws when upload response includes rc error', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    internal.mtu = 120;

    jest.spyOn(internal, 'sendRequest').mockResolvedValueOnce({ rc: 8 });
    await expect(client.uploadImage(new Uint8Array(8), 0)).rejects.toThrow(
      'Image upload error at offset 0: rc=8'
    );
  });

  it('throws when upload response includes grouped error', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    internal.mtu = 120;

    jest.spyOn(internal, 'sendRequest').mockResolvedValueOnce({ err: { group: 1, rc: 2 } });
    await expect(client.uploadImage(new Uint8Array(8), 0)).rejects.toThrow(
      'Image upload error at offset 0: group=1, rc=2'
    );
  });

  it('throws when upload stalls at same offset repeatedly', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    internal.mtu = 120;

    jest.spyOn(internal, 'sendRequest').mockResolvedValue({ off: 0 });
    await expect(client.uploadImage(new Uint8Array(4), 0)).rejects.toThrow(
      'Image upload stalled at offset 0'
    );
  });

  it('throws when server returns an invalid upload offset', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    internal.mtu = 120;

    jest.spyOn(internal, 'sendRequest').mockResolvedValueOnce({ off: 999 });
    await expect(client.uploadImage(new Uint8Array(4), 0)).rejects.toThrow(
      'Image upload error: invalid offset 999 (total=4)'
    );
  });

  it('uses sane chunk floors when mtu is very small', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    internal.mtu = 1;

    const sendRequestSpy = jest
      .spyOn(internal, 'sendRequest')
      .mockResolvedValueOnce({ off: 1 })
      .mockResolvedValueOnce({ off: 2 })
      .mockResolvedValueOnce({ off: 3 });

    await client.uploadImage(Uint8Array.from([1, 2, 3]), 0);
    expect(sendRequestSpy).toHaveBeenCalledTimes(3);
  });
});

describe('McuMgrClient command wrappers', () => {
  it('maps getImageState responses', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    jest.spyOn(internal, 'sendRequest').mockResolvedValueOnce({
      images: [
        {
          image: 0,
          slot: 1,
          version: '1.2.3',
          hash: [0, 1, 2],
          confirmed: true,
        },
      ],
      splitStatus: 1,
    });

    const state = await client.getImageState();
    expect(state.splitStatus).toBe(1);
    expect(state.images[0].hash).toBeInstanceOf(Uint8Array);
    expect(Array.from(state.images[0].hash || [])).toEqual([0, 1, 2]);
  });

  it('throws for getImageState rc/err responses', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;

    jest.spyOn(internal, 'sendRequest').mockResolvedValueOnce({ rc: 7 });
    await expect(client.getImageState()).rejects.toThrow('Image state error: rc=7');

    jest.spyOn(internal, 'sendRequest').mockResolvedValueOnce({ err: { group: 1, rc: 9 } });
    await expect(client.getImageState()).rejects.toThrow('Image state error: group=1, rc=9');
  });

  it('setImageState sends payload with hash and confirm flag', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    const sendRequestSpy = jest.spyOn(internal, 'sendRequest').mockResolvedValueOnce({ images: [] });
    const hash = Uint8Array.from([10, 20, 30]);

    await client.setImageState(hash, true);
    expect(sendRequestSpy).toHaveBeenCalledWith(
      SmpOp.WRITE_REQUEST,
      SmpGroup.IMAGE,
      ImageCmd.STATE,
      { confirm: true, hash: Uint8Array.from(hash) }
    );
  });

  it('setImageState propagates rc/err responses', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;

    jest.spyOn(internal, 'sendRequest').mockResolvedValueOnce({ rc: 3 });
    await expect(client.setImageState(undefined, false)).rejects.toThrow('Set image state error: rc=3');

    jest.spyOn(internal, 'sendRequest').mockResolvedValueOnce({ err: { group: 1, rc: 7 } });
    await expect(client.setImageState(undefined, false)).rejects.toThrow(
      'Set image state error: group=1, rc=7'
    );
  });

  it('eraseImage and getSlotInfo propagate rc/err', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;

    jest.spyOn(internal, 'sendRequest').mockResolvedValueOnce({ rc: 5 });
    await expect(client.eraseImage(1)).rejects.toThrow('Image erase error: rc=5');

    jest.spyOn(internal, 'sendRequest').mockResolvedValueOnce({ err: { group: 1, rc: 4 } });
    await expect(client.getSlotInfo()).rejects.toThrow('Slot info error: group=1, rc=4');
  });

  it('eraseImage propagates grouped error response', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;

    jest.spyOn(internal, 'sendRequest').mockResolvedValueOnce({ err: { group: 1, rc: 2 } });
    await expect(client.eraseImage(1)).rejects.toThrow('Image erase error: group=1, rc=2');
  });

  it('getSlotInfo returns response and handles rc error', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;

    const slotInfo = { images: [{ image: 0, slots: [{ slot: 0, size: 1024 }] }] };
    jest.spyOn(internal, 'sendRequest').mockResolvedValueOnce(slotInfo);
    await expect(client.getSlotInfo()).resolves.toEqual(slotInfo);

    jest.spyOn(internal, 'sendRequest').mockResolvedValueOnce({ rc: 6 });
    await expect(client.getSlotInfo()).rejects.toThrow('Slot info error: rc=6');
  });

  it('echo/reset/getMcuMgrParams wrapper behavior', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;

    jest.spyOn(internal, 'sendRequest').mockResolvedValueOnce({ r: 'pong' });
    await expect(client.echo('ping')).resolves.toBe('pong');

    jest.spyOn(internal, 'sendRequest').mockResolvedValueOnce({});
    await expect(client.echo('ping')).resolves.toBe('');

    jest.spyOn(internal, 'sendRequest').mockRejectedValueOnce(new Error('disconnect during reset'));
    await expect(client.reset()).resolves.toBeUndefined();

    jest.spyOn(internal, 'sendRequest').mockResolvedValueOnce({});
    await expect(client.getMcuMgrParams()).resolves.toEqual({ buf_size: 0, buf_count: 0 });
  });

  it('performFirmwareUpdate orchestrates erase/upload/state/reset', async () => {
    const client = new McuMgrClient({} as never);
    const onStatus = jest.fn();
    const onProgress = jest.fn();
    const hash = Uint8Array.from([1, 2, 3, 4]);

    jest.spyOn(client, 'eraseImage').mockResolvedValueOnce();
    jest.spyOn(client, 'uploadImage').mockResolvedValueOnce();
    jest.spyOn(client, 'getImageState').mockResolvedValueOnce({
      images: [{ image: 0, slot: 1, version: '1.0.0', hash }],
    });
    jest.spyOn(client, 'setImageState').mockResolvedValueOnce({ images: [] });
    jest.spyOn(client, 'reset').mockResolvedValueOnce();

    await client.performFirmwareUpdate(Uint8Array.from([1, 2, 3]), {
      imageIndex: 0,
      eraseFirst: true,
      markForTest: true,
      resetAfterUpload: true,
      onStatus,
      onProgress,
    });

    expect(client.eraseImage).toHaveBeenCalledWith(1);
    expect(client.uploadImage).toHaveBeenCalledWith(expect.any(Uint8Array), 0, onProgress);
    expect(client.setImageState).toHaveBeenCalledWith(hash, false);
    expect(client.reset).toHaveBeenCalled();
    expect(onStatus).toHaveBeenCalledWith('Firmware update complete!');
  });

  it('performFirmwareUpdate surfaces failures via status and throw', async () => {
    const client = new McuMgrClient({} as never);
    const onStatus = jest.fn();

    jest.spyOn(client, 'eraseImage').mockRejectedValueOnce(new Error('erase failed'));
    await expect(
      client.performFirmwareUpdate(new Uint8Array([1]), { onStatus })
    ).rejects.toThrow('erase failed');

    expect(onStatus).toHaveBeenCalledWith('Update failed: Error: erase failed');
  });

  it('confirmCurrentImage delegates to setImageState confirm=true', async () => {
    const client = new McuMgrClient({} as never);
    const spy = jest.spyOn(client, 'setImageState').mockResolvedValueOnce({ images: [] });
    await client.confirmCurrentImage();
    expect(spy).toHaveBeenCalledWith(undefined, true);
  });
});

// Named type for the SMP notification callback the mocks capture. Deliberately NOT
// `typeof monitorCallback` on the mock param: at that expression position the variable
// is still narrowed to its `null` initializer, so newer TypeScript resolves the typeof
// query to `null`, every assignment then keeps the variable narrowed to `null`, and the
// later `monitorCallback?.(...)` calls fail with "Type 'never' has no call signatures".
type SmpMonitorCallback = (error: unknown, char: { value?: string } | null) => void;

describe('McuMgrClient initialize behavior', () => {
  it('discovers SMP characteristic, starts monitor, and negotiates MTU', async () => {
    const monitorSubscription = { remove: jest.fn() };
    let monitorCallback: SmpMonitorCallback | null = null;

    const characteristic = {
      uuid: SMP_CHARACTERISTIC_UUID,
      monitor: jest.fn((cb: SmpMonitorCallback) => {
        monitorCallback = cb;
        return monitorSubscription;
      }),
      writeWithoutResponse: jest.fn(async () => undefined),
    };
    const service = {
      uuid: SMP_SERVICE_UUID,
      characteristics: jest.fn(async () => [characteristic]),
    };
    const device = {
      discoverAllServicesAndCharacteristics: jest.fn(async () => undefined),
      services: jest.fn(async () => [service]),
      requestMTU: jest.fn(async () => 200),
    };

    const client = new McuMgrClient(device as never);
    await client.initialize();

    expect(device.discoverAllServicesAndCharacteristics).toHaveBeenCalled();
    expect(service.characteristics).toHaveBeenCalled();
    expect(characteristic.monitor).toHaveBeenCalled();
    expect((client as any).mtu).toBe(197);

    const responsePacket = buildSmpPacket({ images: [] });
    expect(monitorCallback).not.toBeNull();
    // Cast: TS never sees closure assignments from the outer scope, so the variable
    // stays narrowed to its `null` initializer here (guarded by the expect above).
    (monitorCallback as unknown as SmpMonitorCallback)(null, { value: uint8ArrayToBase64(responsePacket) });
  });

  it('monitor callback ignores disconnect errors and destroyed state', async () => {
    const monitorSubscription = { remove: jest.fn() };
    let monitorCallback: SmpMonitorCallback | null = null;

    const characteristic = {
      uuid: SMP_CHARACTERISTIC_UUID,
      monitor: jest.fn((cb: SmpMonitorCallback) => {
        monitorCallback = cb;
        return monitorSubscription;
      }),
      writeWithoutResponse: jest.fn(async () => undefined),
    };
    const service = {
      uuid: SMP_SERVICE_UUID,
      characteristics: jest.fn(async () => [characteristic]),
    };
    const device = {
      discoverAllServicesAndCharacteristics: jest.fn(async () => undefined),
      services: jest.fn(async () => [service]),
      requestMTU: jest.fn(async () => 200),
    };

    const client = new McuMgrClient(device as never);
    await client.initialize();
    expect(monitorCallback).not.toBeNull();

    // Casts: same closure-assignment narrowing limitation as the test above.
    (monitorCallback as unknown as SmpMonitorCallback)({ message: 'device disconnect' }, null);
    client.destroy();
    (monitorCallback as unknown as SmpMonitorCallback)(null, { value: uint8ArrayToBase64(buildSmpPacket({})) });

    expect(monitorSubscription.remove).toHaveBeenCalled();
  });

  it('monitor callback rejects pending request for non-disconnect errors', async () => {
    jest.useFakeTimers();
    const monitorSubscription = { remove: jest.fn() };
    let monitorCallback: SmpMonitorCallback | null = null;

    const characteristic = {
      uuid: SMP_CHARACTERISTIC_UUID,
      monitor: jest.fn((cb: SmpMonitorCallback) => {
        monitorCallback = cb;
        return monitorSubscription;
      }),
      writeWithoutResponse: jest.fn(async () => undefined),
    };
    const service = {
      uuid: SMP_SERVICE_UUID,
      characteristics: jest.fn(async () => [characteristic]),
    };
    const device = {
      discoverAllServicesAndCharacteristics: jest.fn(async () => undefined),
      services: jest.fn(async () => [service]),
      requestMTU: jest.fn(async () => 200),
    };

    const client = new McuMgrClient(device as never);
    await client.initialize();
    const internal = client as any;

    const requestPromise = internal.sendRequest(
      SmpOp.READ_REQUEST,
      SmpGroup.IMAGE,
      ImageCmd.STATE,
      {},
      1000
    );
    const assertion = expect(requestPromise).rejects.toEqual({ message: 'SMP failed' });
    // See the comment in the "cleans up pending responses when destroyed" test above - the
    // responseRejecter isn't set until requestChain's queued microtask runs.
    await Promise.resolve();
    // Cast: same closure-assignment narrowing limitation as the tests above.
    (monitorCallback as unknown as SmpMonitorCallback)({ message: 'SMP failed' }, null);
    await assertion;
  });

  it('throws when SMP characteristic is missing', async () => {
    const service = {
      uuid: SMP_SERVICE_UUID,
      characteristics: jest.fn(async () => []),
    };
    const device = {
      discoverAllServicesAndCharacteristics: jest.fn(async () => undefined),
      services: jest.fn(async () => [service]),
      requestMTU: jest.fn(async () => 200),
    };

    const client = new McuMgrClient(device as never);
    await expect(client.initialize()).rejects.toThrow('SMP characteristic not found');
  });

  it('keeps default MTU when negotiation fails', async () => {
    const monitorSubscription = { remove: jest.fn() };
    const characteristic = {
      uuid: SMP_CHARACTERISTIC_UUID,
      monitor: jest.fn(() => monitorSubscription),
      writeWithoutResponse: jest.fn(async () => undefined),
    };
    const service = {
      uuid: SMP_SERVICE_UUID,
      characteristics: jest.fn(async () => [characteristic]),
    };
    const device = {
      discoverAllServicesAndCharacteristics: jest.fn(async () => undefined),
      services: jest.fn(async () => [service]),
      requestMTU: jest.fn(async () => {
        throw new Error('mtu fail');
      }),
    };

    const client = new McuMgrClient(device as never);
    await client.initialize();
    expect((client as any).mtu).toBe(400);
  });
});

describe('wire format sanity', () => {
  it('builds packets with expected header size', () => {
    const packet = buildSmpPacket({ hello: true }, { sequence: 7 });
    const header = packet.slice(0, SMP_HEADER_SIZE);
    const parsed = parseSmpHeader(header);
    expect(parsed.sequence).toBe(7);
    expect(parsed.length).toBe(packet.length - SMP_HEADER_SIZE);
  });

  it('base64 encodes packet bytes for BLE transport', () => {
    const packet = buildSmpPacket({ ok: true });
    const b64 = uint8ArrayToBase64(packet);
    expect(typeof b64).toBe('string');
    expect(b64.length).toBeGreaterThan(0);
  });
});

describe('SMP error typing', () => {
  it('carries group and rc for the version-1 {err} shape', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    jest
      .spyOn(internal, 'sendRequest')
      .mockResolvedValueOnce({ err: { group: SmpGroup.FS, rc: FsMgmtError.FILE_NOT_FOUND } });

    const error = await client.getFileHash('/NAND:/ext/x.rgbx').catch(e => e);

    expect(error).toBeInstanceOf(SmpCommandError);
    expect(error.group).toBe(SmpGroup.FS);
    expect(error.rc).toBe(FsMgmtError.FILE_NOT_FOUND);
    // Message format is unchanged, so the many `e.message` display sites still work.
    expect(error.message).toBe('File hash error: group=8, rc=3');
  });

  it('carries rc with no group for the legacy bare-rc shape', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    jest.spyOn(internal, 'sendRequest').mockResolvedValueOnce({ rc: 3 });

    const error = await client.getSlotInfo().catch(e => e);

    expect(error).toBeInstanceOf(SmpCommandError);
    expect(error.rc).toBe(3);
    expect(error.group).toBeUndefined();
    expect(error.message).toBe('Slot info error: rc=3');
  });

  it('does not treat a bare rc as a group error', () => {
    // A bare rc is an mcumgr_err_t with no group, so FS "file not found" (3) is
    // indistinguishable from the generic EINVAL (3) — matching it would make
    // getFileSha256 report a real error as "file absent" and re-upload blindly.
    const bare = new SmpCommandError('x', FsMgmtError.FILE_NOT_FOUND, undefined);
    expect(isSmpGroupError(bare, SmpGroup.FS, FsMgmtError.FILE_NOT_FOUND)).toBe(false);
  });

  it('does not match a different group with the same rc', () => {
    const other = new SmpCommandError('x', FsMgmtError.FILE_NOT_FOUND, SmpGroup.IMAGE);
    expect(isSmpGroupError(other, SmpGroup.FS, FsMgmtError.FILE_NOT_FOUND)).toBe(false);
  });

  it('ignores non-SMP errors', () => {
    expect(isSmpGroupError(new Error('boom'), SmpGroup.FS, 3)).toBe(false);
    expect(isSmpGroupError(undefined, SmpGroup.FS, 3)).toBe(false);
  });
});

describe('McuMgrClient getFileSha256', () => {
  it('returns the digest as lowercase hex', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    jest.spyOn(internal, 'sendRequest').mockResolvedValueOnce({
      type: 'sha256',
      len: 3,
      output: Uint8Array.from([0xde, 0xad, 0xbe, 0xef]),
    });

    await expect(client.getFileSha256('/NAND:/ext/x.rgbx')).resolves.toBe('deadbeef');
  });

  it('accepts an ArrayBuffer, which is how some CBOR decoders return byte strings', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    jest.spyOn(internal, 'sendRequest').mockResolvedValueOnce({
      type: 'sha256',
      len: 3,
      output: Uint8Array.from([0x01, 0xff]).buffer,
    });

    await expect(client.getFileSha256('/NAND:/ext/x.rgbx')).resolves.toBe('01ff');
  });

  it('returns null when the device says the file does not exist', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    jest
      .spyOn(internal, 'sendRequest')
      .mockResolvedValueOnce({ err: { group: SmpGroup.FS, rc: FsMgmtError.FILE_NOT_FOUND } });

    await expect(client.getFileSha256('/NAND:/ext/gone.rgbx')).resolves.toBeNull();
  });

  it('rethrows any other device error rather than reporting the file as absent', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    jest
      .spyOn(internal, 'sendRequest')
      .mockResolvedValueOnce({ err: { group: SmpGroup.FS, rc: FsMgmtError.FILE_READ_FAILED } });

    await expect(client.getFileSha256('/NAND:/ext/x.rgbx')).rejects.toThrow(
      'File hash error: group=8, rc=7'
    );
  });

  it('rejects a response that is not a sha256', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    jest
      .spyOn(internal, 'sendRequest')
      .mockResolvedValueOnce({ type: 'crc32', len: 3, output: 12345 });

    await expect(client.getFileSha256('/NAND:/ext/x.rgbx')).rejects.toThrow(
      "Expected a sha256 hash, device returned 'crc32'"
    );
  });

  it('requests the sha256 type from the FS group', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    const spy = jest
      .spyOn(internal, 'sendRequest')
      .mockResolvedValueOnce({ type: 'sha256', len: 1, output: new Uint8Array([0]) });

    await client.getFileSha256('/NAND:/ext/x.rgbx');

    expect(spy.mock.calls[0][1]).toBe(SmpGroup.FS);
    expect(spy.mock.calls[0][2]).toBe(FsCmd.HASH);
    expect(spy.mock.calls[0][3]).toEqual({ name: '/NAND:/ext/x.rgbx', type: 'sha256' });
  });
});

describe('McuMgrClient listDeviceFiles', () => {
  it('decodes the wire entries into named fields', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    const spy = jest.spyOn(internal, 'sendRequest').mockResolvedValueOnce({
      entries: [
        { n: 'plasma.rgbx', disk: true, loaded: true, d: 'Plasma', s: 1, f: false, a: true, r: false },
        // A file uploaded since boot carries no slot fields at all.
        { n: 'new.rgbx', disk: true, loaded: false },
      ],
    });

    const files = await client.listDeviceFiles('ext');

    expect(spy.mock.calls[0][0]).toBe(SmpOp.READ_REQUEST);
    expect(spy.mock.calls[0][1]).toBe(SmpGroup.FILE_MGMT);
    expect(spy.mock.calls[0][2]).toBe(FileMgmtCmd.LIST);
    // No `off` on the first request.
    expect(spy.mock.calls[0][3]).toEqual({ kind: 'ext' });

    expect(files).toEqual([
      {
        name: 'plasma.rgbx',
        onDisk: true,
        loaded: true,
        displayName: 'Plasma',
        slot: 1,
        faulted: false,
        active: true,
        retired: false,
      },
      {
        name: 'new.rgbx',
        onDisk: true,
        loaded: false,
        displayName: undefined,
        slot: undefined,
        faulted: undefined,
        active: undefined,
        retired: undefined,
      },
    ]);
  });

  it('follows the off continuation across pages', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    const spy = jest
      .spyOn(internal, 'sendRequest')
      .mockResolvedValueOnce({
        entries: [{ n: 'a.rgbx', disk: true, loaded: true }],
        off: 1,
      })
      .mockResolvedValueOnce({
        entries: [{ n: 'b.rgbx', disk: true, loaded: true }],
      });

    const files = await client.listDeviceFiles('ext');

    expect(files.map(f => f.name)).toEqual(['a.rgbx', 'b.rgbx']);
    expect(spy.mock.calls[1][3]).toEqual({ kind: 'ext', off: 1 });
  });

  it('surfaces a FILE_MGMT group error as a typed SmpCommandError', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    jest.spyOn(internal, 'sendRequest').mockResolvedValueOnce({
      err: { group: SmpGroup.FILE_MGMT, rc: FileMgmtError.KIND_UNSUPPORTED },
    });

    await expect(client.listDeviceFiles('ext')).rejects.toMatchObject({
      group: SmpGroup.FILE_MGMT,
      rc: FileMgmtError.KIND_UNSUPPORTED,
    });
  });

  it('surfaces old firmware as the group-less legacy rc shape', async () => {
    // Firmware without the group answers with a bare MGMT_ERR_ENOTSUP rc — the
    // signal callers use to hide management affordances. It must stay
    // distinguishable from a group-64 error (group undefined, not 64).
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    jest.spyOn(internal, 'sendRequest').mockResolvedValueOnce({ rc: 8 });

    await expect(client.listDeviceFiles('ext')).rejects.toMatchObject({
      group: undefined,
      rc: 8,
    });
  });

  it('refuses to follow continuations forever', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    jest.spyOn(internal, 'sendRequest').mockResolvedValue({ entries: [], off: 1 });

    await expect(client.listDeviceFiles('ext')).rejects.toThrow(
      'kept returning LIST continuations'
    );
  });
});

describe('McuMgrClient deleteDeviceFile', () => {
  it('closes any lingering fs_mgmt handle before deleting', async () => {
    // FF_FS_LOCK=0: a delete racing a lingering upload handle could corrupt the
    // FAT, so close-first is load-bearing, not politeness.
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    const spy = jest
      .spyOn(internal, 'sendRequest')
      .mockResolvedValueOnce({}) // FS CLOSE
      .mockResolvedValueOnce({}); // FILE_MGMT DELETE

    await client.deleteDeviceFile('hello.rgbx');

    expect(spy).toHaveBeenCalledTimes(2);
    expect(spy.mock.calls[0][1]).toBe(SmpGroup.FS);
    expect(spy.mock.calls[0][2]).toBe(FsCmd.CLOSE);
    expect(spy.mock.calls[1][0]).toBe(SmpOp.WRITE_REQUEST);
    expect(spy.mock.calls[1][1]).toBe(SmpGroup.FILE_MGMT);
    expect(spy.mock.calls[1][2]).toBe(FileMgmtCmd.DELETE);
    expect(spy.mock.calls[1][3]).toEqual({ kind: 'ext', name: 'hello.rgbx' });
    // Deletes do real work device-side (close + unlink + retire + purge); the
    // 5 s default made a COMPLETED delete look failed on a slow FAT op.
    expect(spy.mock.calls[1][4]).toBe(30000);
  });

  it('rejects wire-overlength names locally with an explanation', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    const spy = jest.spyOn(internal, 'sendRequest');

    await expect(client.deleteDeviceFile('x'.repeat(256) + '.rgbx')).rejects.toThrow(
      'not deletable over SMP'
    );
    await expect(client.deleteDeviceFile('')).rejects.toThrow('not deletable over SMP');
    expect(spy).not.toHaveBeenCalled();
  });

  it('still deletes when the close is refused device-side', async () => {
    // Nothing open (or old firmware) answers CLOSE with an error; that must not
    // turn a safe delete into a failure.
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    const spy = jest
      .spyOn(internal, 'sendRequest')
      .mockResolvedValueOnce({ rc: 8 }) // CLOSE: ENOTSUP
      .mockResolvedValueOnce({}); // DELETE

    await expect(client.deleteDeviceFile('hello.rgbx')).resolves.toBeUndefined();
    expect(spy).toHaveBeenCalledTimes(2);
  });

  it('propagates a transport failure from the close instead of deleting blind', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    const spy = jest
      .spyOn(internal, 'sendRequest')
      .mockRejectedValueOnce(new Error('SMP request timeout after 5000ms'));

    await expect(client.deleteDeviceFile('hello.rgbx')).rejects.toThrow('timeout');
    expect(spy).toHaveBeenCalledTimes(1);
  });

  it('surfaces device-side refusals with the FILE_MGMT group and rc', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    jest
      .spyOn(internal, 'sendRequest')
      .mockResolvedValueOnce({}) // CLOSE
      .mockResolvedValueOnce({
        err: { group: SmpGroup.FILE_MGMT, rc: FileMgmtError.NOT_FOUND },
      });

    await expect(client.deleteDeviceFile('gone.rgbx')).rejects.toMatchObject({
      group: SmpGroup.FILE_MGMT,
      rc: FileMgmtError.NOT_FOUND,
    });
  });
});

describe('McuMgrClient uploadFile', () => {
  it('sends len only in the first packet and repeats the name in every packet', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    internal.mtu = 80;

    const spy = jest
      .spyOn(internal, 'sendRequest')
      .mockResolvedValueOnce({ off: 6 })
      .mockResolvedValueOnce({ off: 12 });

    const onProgress = jest.fn();
    await client.uploadFile('/NAND:/ext/x.rgbx', new Uint8Array(12), onProgress);

    expect(spy).toHaveBeenCalledTimes(2);

    const first = spy.mock.calls[0][3] as any;
    expect(first.off).toBe(0);
    expect(first.len).toBe(12);
    expect(first.name).toBe('/NAND:/ext/x.rgbx');

    const second = spy.mock.calls[1][3] as any;
    expect(second.off).toBe(6);
    expect(second.len).toBeUndefined();
    // The name is NOT optional on subsequent packets, unlike image upload's
    // image/sha fields — the device needs it to reopen the file.
    expect(second.name).toBe('/NAND:/ext/x.rgbx');

    expect(onProgress).toHaveBeenNthCalledWith(1, 6, 12);
    expect(onProgress).toHaveBeenNthCalledWith(2, 12, 12);
  });

  it('shrinks the chunk to make room for the repeated file name', async () => {
    // The same mtu that gives image upload 16-byte chunks must yield
    // 16 - name.length here, or a long path silently pushes packets past the MTU.
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    internal.mtu = 80;

    const shortName = '/a';
    // Complete the transfer in one response so the loop ends after the first
    // request; only that request's chunk size is under test here.
    const spy = jest.spyOn(internal, 'sendRequest').mockResolvedValue({ off: 100 });

    await client.uploadFile(shortName, new Uint8Array(100));
    expect((spy.mock.calls[0][3] as any).data.length).toBe(80 - 64 - shortName.length);
  });

  it('never produces a non-positive chunk size for a very long path', async () => {
    // Without the floor guard this loops forever sending nothing.
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    internal.mtu = 80;

    // Complete the transfer in one response so the loop ends after the first
    // request; only that request's chunk size is under test here.
    const spy = jest.spyOn(internal, 'sendRequest').mockResolvedValue({ off: 100 });
    await client.uploadFile('/NAND:/ext/a-very-long-extension-name.rgbx', new Uint8Array(100));

    expect((spy.mock.calls[0][3] as any).data.length).toBeGreaterThanOrEqual(1);
  });

  it('sends exactly one request for a zero-length file', async () => {
    // Still needs a request to create/truncate the file on the device.
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    internal.mtu = 80;

    const spy = jest.spyOn(internal, 'sendRequest').mockResolvedValueOnce({ off: 0 });
    await client.uploadFile('/NAND:/ext/x.rgbx', new Uint8Array(0));

    expect(spy).toHaveBeenCalledTimes(1);
    expect((spy.mock.calls[0][3] as any).len).toBe(0);
  });

  it('honours a device-supplied rewind of the offset', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    internal.mtu = 80;

    const spy = jest
      .spyOn(internal, 'sendRequest')
      .mockResolvedValueOnce({ off: 8 })
      .mockResolvedValueOnce({ off: 4 }) // device rewinds
      .mockResolvedValueOnce({ off: 12 });

    await client.uploadFile('/NAND:/ext/x.rgbx', new Uint8Array(12));

    expect(spy).toHaveBeenCalledTimes(3);
    expect((spy.mock.calls[2][3] as any).off).toBe(4);
  });

  it('gives up when the device stops advancing the offset', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    internal.mtu = 80;

    jest.spyOn(internal, 'sendRequest').mockResolvedValue({ off: 0 });

    await expect(client.uploadFile('/NAND:/ext/x.rgbx', new Uint8Array(12))).rejects.toThrow(
      'File upload stalled at offset 0'
    );
  });

  it('rejects an out-of-range offset from the device', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    internal.mtu = 80;

    jest.spyOn(internal, 'sendRequest').mockResolvedValueOnce({ off: 99 });

    await expect(client.uploadFile('/NAND:/ext/x.rgbx', new Uint8Array(12))).rejects.toThrow(
      'File upload error: invalid offset 99 (total=12)'
    );
  });

  it('surfaces a device-side write error', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    internal.mtu = 80;

    jest
      .spyOn(internal, 'sendRequest')
      .mockResolvedValueOnce({ err: { group: SmpGroup.FS, rc: FsMgmtError.FILE_WRITE_FAILED } });

    await expect(client.uploadFile('/NAND:/ext/x.rgbx', new Uint8Array(12))).rejects.toThrow(
      'File upload error at offset 0: group=8, rc=10'
    );
  });

  it('writes to the FS group upload command', async () => {
    const client = new McuMgrClient({} as never);
    const internal = client as any;
    internal.mtu = 80;

    const spy = jest.spyOn(internal, 'sendRequest').mockResolvedValueOnce({ off: 4 });
    await client.uploadFile('/NAND:/ext/x.rgbx', new Uint8Array(4));

    expect(spy.mock.calls[0][0]).toBe(SmpOp.WRITE_REQUEST);
    expect(spy.mock.calls[0][1]).toBe(SmpGroup.FS);
    expect(spy.mock.calls[0][2]).toBe(FsCmd.DOWNLOAD_UPLOAD);
  });
});

// meshemu batching: copies one ExecuteIndirect(DispatchMesh) argument record (x, y, z) into the proxy's own argument
// ring, cut so x * y * z <= cap (the scratch room the batch gave the draw). Groups beyond the cap are dropped, as
// groups beyond maxGroups always were.
#define RS "RootConstants(num32BitConstants=1, b0), SRV(t0), UAV(u0)"
cbuffer C : register(b0) { uint cap; };
ByteAddressBuffer Src : register(t0);
RWByteAddressBuffer Dst : register(u0);

[RootSignature(RS)]
[numthreads(1, 1, 1)]
void main() {
    uint3 d = Src.Load3(0);
    // 32-bit only (no Int64 ops needed): each step divides before it multiplies.
    if (d.x && d.y && d.z) {
        if (d.x > cap) { d.x = cap; d.y = 1; d.z = 1; }
        else if (d.y > cap / d.x) { d.y = cap / d.x; d.z = 1; }
        else if (d.z > cap / (d.x * d.y)) { d.z = cap / (d.x * d.y); }
    }
    Dst.Store3(0, d);
}

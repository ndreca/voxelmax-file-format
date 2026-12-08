/* SPDX-License-Identifier: MIT
 * Voxel Max .vmax reader in one ISO C99 header, libc only.
 *
 * The compact record API below (vmax_crc32c, vmax_next, vmax_write_record) is
 * header-only: a view borrows its input buffer, payloads remain in their stored
 * encoding, and it needs no allocation or global state.
 *
 * The reader (scenes, object files, palettes, animations) is declared after it.
 * Define VMAX_IMPLEMENTATION in exactly one translation unit before including
 * this file to compile its definitions. The LZFSE decoder in the implementation
 * is ported from the reference implementation and keeps its BSD-3-Clause notice.
 */
#ifndef VOXELMAX_VMAX_H
#define VOXELMAX_VMAX_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define VMAX_LIMIT UINT32_C(1073741824)
/* Fuzzing builds skip checksum comparisons so mutations reach the parsers behind them. */
#ifdef FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION
#define VMAX_CHECKSUM_OK(computed, stored) ((void)(computed), (void)(stored), 1)
#else
#define VMAX_CHECKSUM_OK(computed, stored) ((computed) == (stored))
#endif
#define VMAX_UNKNOWN_SIZE UINT32_MAX
enum vmax_kind { VMAX_CONTENTS = 2, VMAX_HISTORY = 3 };
enum vmax_codec { VMAX_RAW, VMAX_LZ4, VMAX_LZFSE };
enum vmax_type { VMAX_NONE, VMAX_META, VMAX_SIDX, VMAX_SDAT, VMAX_SMSK, VMAX_MASK };
typedef struct {
    unsigned kind, type, codec, more;
    uint32_t decoded_size;
    const uint8_t *stored;
    size_t size;
} vmax_record;

static const uint32_t vmax_crc32c_table[8][256] = {
    {
        0x00000000, 0xf26b8303, 0xe13b70f7, 0x1350f3f4, 0xc79a971f, 0x35f1141c, 0x26a1e7e8, 0xd4ca64eb,
        0x8ad958cf, 0x78b2dbcc, 0x6be22838, 0x9989ab3b, 0x4d43cfd0, 0xbf284cd3, 0xac78bf27, 0x5e133c24,
        0x105ec76f, 0xe235446c, 0xf165b798, 0x030e349b, 0xd7c45070, 0x25afd373, 0x36ff2087, 0xc494a384,
        0x9a879fa0, 0x68ec1ca3, 0x7bbcef57, 0x89d76c54, 0x5d1d08bf, 0xaf768bbc, 0xbc267848, 0x4e4dfb4b,
        0x20bd8ede, 0xd2d60ddd, 0xc186fe29, 0x33ed7d2a, 0xe72719c1, 0x154c9ac2, 0x061c6936, 0xf477ea35,
        0xaa64d611, 0x580f5512, 0x4b5fa6e6, 0xb93425e5, 0x6dfe410e, 0x9f95c20d, 0x8cc531f9, 0x7eaeb2fa,
        0x30e349b1, 0xc288cab2, 0xd1d83946, 0x23b3ba45, 0xf779deae, 0x05125dad, 0x1642ae59, 0xe4292d5a,
        0xba3a117e, 0x4851927d, 0x5b016189, 0xa96ae28a, 0x7da08661, 0x8fcb0562, 0x9c9bf696, 0x6ef07595,
        0x417b1dbc, 0xb3109ebf, 0xa0406d4b, 0x522bee48, 0x86e18aa3, 0x748a09a0, 0x67dafa54, 0x95b17957,
        0xcba24573, 0x39c9c670, 0x2a993584, 0xd8f2b687, 0x0c38d26c, 0xfe53516f, 0xed03a29b, 0x1f682198,
        0x5125dad3, 0xa34e59d0, 0xb01eaa24, 0x42752927, 0x96bf4dcc, 0x64d4cecf, 0x77843d3b, 0x85efbe38,
        0xdbfc821c, 0x2997011f, 0x3ac7f2eb, 0xc8ac71e8, 0x1c661503, 0xee0d9600, 0xfd5d65f4, 0x0f36e6f7,
        0x61c69362, 0x93ad1061, 0x80fde395, 0x72966096, 0xa65c047d, 0x5437877e, 0x4767748a, 0xb50cf789,
        0xeb1fcbad, 0x197448ae, 0x0a24bb5a, 0xf84f3859, 0x2c855cb2, 0xdeeedfb1, 0xcdbe2c45, 0x3fd5af46,
        0x7198540d, 0x83f3d70e, 0x90a324fa, 0x62c8a7f9, 0xb602c312, 0x44694011, 0x5739b3e5, 0xa55230e6,
        0xfb410cc2, 0x092a8fc1, 0x1a7a7c35, 0xe811ff36, 0x3cdb9bdd, 0xceb018de, 0xdde0eb2a, 0x2f8b6829,
        0x82f63b78, 0x709db87b, 0x63cd4b8f, 0x91a6c88c, 0x456cac67, 0xb7072f64, 0xa457dc90, 0x563c5f93,
        0x082f63b7, 0xfa44e0b4, 0xe9141340, 0x1b7f9043, 0xcfb5f4a8, 0x3dde77ab, 0x2e8e845f, 0xdce5075c,
        0x92a8fc17, 0x60c37f14, 0x73938ce0, 0x81f80fe3, 0x55326b08, 0xa759e80b, 0xb4091bff, 0x466298fc,
        0x1871a4d8, 0xea1a27db, 0xf94ad42f, 0x0b21572c, 0xdfeb33c7, 0x2d80b0c4, 0x3ed04330, 0xccbbc033,
        0xa24bb5a6, 0x502036a5, 0x4370c551, 0xb11b4652, 0x65d122b9, 0x97baa1ba, 0x84ea524e, 0x7681d14d,
        0x2892ed69, 0xdaf96e6a, 0xc9a99d9e, 0x3bc21e9d, 0xef087a76, 0x1d63f975, 0x0e330a81, 0xfc588982,
        0xb21572c9, 0x407ef1ca, 0x532e023e, 0xa145813d, 0x758fe5d6, 0x87e466d5, 0x94b49521, 0x66df1622,
        0x38cc2a06, 0xcaa7a905, 0xd9f75af1, 0x2b9cd9f2, 0xff56bd19, 0x0d3d3e1a, 0x1e6dcdee, 0xec064eed,
        0xc38d26c4, 0x31e6a5c7, 0x22b65633, 0xd0ddd530, 0x0417b1db, 0xf67c32d8, 0xe52cc12c, 0x1747422f,
        0x49547e0b, 0xbb3ffd08, 0xa86f0efc, 0x5a048dff, 0x8ecee914, 0x7ca56a17, 0x6ff599e3, 0x9d9e1ae0,
        0xd3d3e1ab, 0x21b862a8, 0x32e8915c, 0xc083125f, 0x144976b4, 0xe622f5b7, 0xf5720643, 0x07198540,
        0x590ab964, 0xab613a67, 0xb831c993, 0x4a5a4a90, 0x9e902e7b, 0x6cfbad78, 0x7fab5e8c, 0x8dc0dd8f,
        0xe330a81a, 0x115b2b19, 0x020bd8ed, 0xf0605bee, 0x24aa3f05, 0xd6c1bc06, 0xc5914ff2, 0x37faccf1,
        0x69e9f0d5, 0x9b8273d6, 0x88d28022, 0x7ab90321, 0xae7367ca, 0x5c18e4c9, 0x4f48173d, 0xbd23943e,
        0xf36e6f75, 0x0105ec76, 0x12551f82, 0xe03e9c81, 0x34f4f86a, 0xc69f7b69, 0xd5cf889d, 0x27a40b9e,
        0x79b737ba, 0x8bdcb4b9, 0x988c474d, 0x6ae7c44e, 0xbe2da0a5, 0x4c4623a6, 0x5f16d052, 0xad7d5351,
    },
    {
        0x00000000, 0x13a29877, 0x274530ee, 0x34e7a899, 0x4e8a61dc, 0x5d28f9ab, 0x69cf5132, 0x7a6dc945,
        0x9d14c3b8, 0x8eb65bcf, 0xba51f356, 0xa9f36b21, 0xd39ea264, 0xc03c3a13, 0xf4db928a, 0xe7790afd,
        0x3fc5f181, 0x2c6769f6, 0x1880c16f, 0x0b225918, 0x714f905d, 0x62ed082a, 0x560aa0b3, 0x45a838c4,
        0xa2d13239, 0xb173aa4e, 0x859402d7, 0x96369aa0, 0xec5b53e5, 0xfff9cb92, 0xcb1e630b, 0xd8bcfb7c,
        0x7f8be302, 0x6c297b75, 0x58ced3ec, 0x4b6c4b9b, 0x310182de, 0x22a31aa9, 0x1644b230, 0x05e62a47,
        0xe29f20ba, 0xf13db8cd, 0xc5da1054, 0xd6788823, 0xac154166, 0xbfb7d911, 0x8b507188, 0x98f2e9ff,
        0x404e1283, 0x53ec8af4, 0x670b226d, 0x74a9ba1a, 0x0ec4735f, 0x1d66eb28, 0x298143b1, 0x3a23dbc6,
        0xdd5ad13b, 0xcef8494c, 0xfa1fe1d5, 0xe9bd79a2, 0x93d0b0e7, 0x80722890, 0xb4958009, 0xa737187e,
        0xff17c604, 0xecb55e73, 0xd852f6ea, 0xcbf06e9d, 0xb19da7d8, 0xa23f3faf, 0x96d89736, 0x857a0f41,
        0x620305bc, 0x71a19dcb, 0x45463552, 0x56e4ad25, 0x2c896460, 0x3f2bfc17, 0x0bcc548e, 0x186eccf9,
        0xc0d23785, 0xd370aff2, 0xe797076b, 0xf4359f1c, 0x8e585659, 0x9dface2e, 0xa91d66b7, 0xbabffec0,
        0x5dc6f43d, 0x4e646c4a, 0x7a83c4d3, 0x69215ca4, 0x134c95e1, 0x00ee0d96, 0x3409a50f, 0x27ab3d78,
        0x809c2506, 0x933ebd71, 0xa7d915e8, 0xb47b8d9f, 0xce1644da, 0xddb4dcad, 0xe9537434, 0xfaf1ec43,
        0x1d88e6be, 0x0e2a7ec9, 0x3acdd650, 0x296f4e27, 0x53028762, 0x40a01f15, 0x7447b78c, 0x67e52ffb,
        0xbf59d487, 0xacfb4cf0, 0x981ce469, 0x8bbe7c1e, 0xf1d3b55b, 0xe2712d2c, 0xd69685b5, 0xc5341dc2,
        0x224d173f, 0x31ef8f48, 0x050827d1, 0x16aabfa6, 0x6cc776e3, 0x7f65ee94, 0x4b82460d, 0x5820de7a,
        0xfbc3faf9, 0xe861628e, 0xdc86ca17, 0xcf245260, 0xb5499b25, 0xa6eb0352, 0x920cabcb, 0x81ae33bc,
        0x66d73941, 0x7575a136, 0x419209af, 0x523091d8, 0x285d589d, 0x3bffc0ea, 0x0f186873, 0x1cbaf004,
        0xc4060b78, 0xd7a4930f, 0xe3433b96, 0xf0e1a3e1, 0x8a8c6aa4, 0x992ef2d3, 0xadc95a4a, 0xbe6bc23d,
        0x5912c8c0, 0x4ab050b7, 0x7e57f82e, 0x6df56059, 0x1798a91c, 0x043a316b, 0x30dd99f2, 0x237f0185,
        0x844819fb, 0x97ea818c, 0xa30d2915, 0xb0afb162, 0xcac27827, 0xd960e050, 0xed8748c9, 0xfe25d0be,
        0x195cda43, 0x0afe4234, 0x3e19eaad, 0x2dbb72da, 0x57d6bb9f, 0x447423e8, 0x70938b71, 0x63311306,
        0xbb8de87a, 0xa82f700d, 0x9cc8d894, 0x8f6a40e3, 0xf50789a6, 0xe6a511d1, 0xd242b948, 0xc1e0213f,
        0x26992bc2, 0x353bb3b5, 0x01dc1b2c, 0x127e835b, 0x68134a1e, 0x7bb1d269, 0x4f567af0, 0x5cf4e287,
        0x04d43cfd, 0x1776a48a, 0x23910c13, 0x30339464, 0x4a5e5d21, 0x59fcc556, 0x6d1b6dcf, 0x7eb9f5b8,
        0x99c0ff45, 0x8a626732, 0xbe85cfab, 0xad2757dc, 0xd74a9e99, 0xc4e806ee, 0xf00fae77, 0xe3ad3600,
        0x3b11cd7c, 0x28b3550b, 0x1c54fd92, 0x0ff665e5, 0x759baca0, 0x663934d7, 0x52de9c4e, 0x417c0439,
        0xa6050ec4, 0xb5a796b3, 0x81403e2a, 0x92e2a65d, 0xe88f6f18, 0xfb2df76f, 0xcfca5ff6, 0xdc68c781,
        0x7b5fdfff, 0x68fd4788, 0x5c1aef11, 0x4fb87766, 0x35d5be23, 0x26772654, 0x12908ecd, 0x013216ba,
        0xe64b1c47, 0xf5e98430, 0xc10e2ca9, 0xd2acb4de, 0xa8c17d9b, 0xbb63e5ec, 0x8f844d75, 0x9c26d502,
        0x449a2e7e, 0x5738b609, 0x63df1e90, 0x707d86e7, 0x0a104fa2, 0x19b2d7d5, 0x2d557f4c, 0x3ef7e73b,
        0xd98eedc6, 0xca2c75b1, 0xfecbdd28, 0xed69455f, 0x97048c1a, 0x84a6146d, 0xb041bcf4, 0xa3e32483,
    },
    {
        0x00000000, 0xa541927e, 0x4f6f520d, 0xea2ec073, 0x9edea41a, 0x3b9f3664, 0xd1b1f617, 0x74f06469,
        0x38513ec5, 0x9d10acbb, 0x773e6cc8, 0xd27ffeb6, 0xa68f9adf, 0x03ce08a1, 0xe9e0c8d2, 0x4ca15aac,
        0x70a27d8a, 0xd5e3eff4, 0x3fcd2f87, 0x9a8cbdf9, 0xee7cd990, 0x4b3d4bee, 0xa1138b9d, 0x045219e3,
        0x48f3434f, 0xedb2d131, 0x079c1142, 0xa2dd833c, 0xd62de755, 0x736c752b, 0x9942b558, 0x3c032726,
        0xe144fb14, 0x4405696a, 0xae2ba919, 0x0b6a3b67, 0x7f9a5f0e, 0xdadbcd70, 0x30f50d03, 0x95b49f7d,
        0xd915c5d1, 0x7c5457af, 0x967a97dc, 0x333b05a2, 0x47cb61cb, 0xe28af3b5, 0x08a433c6, 0xade5a1b8,
        0x91e6869e, 0x34a714e0, 0xde89d493, 0x7bc846ed, 0x0f382284, 0xaa79b0fa, 0x40577089, 0xe516e2f7,
        0xa9b7b85b, 0x0cf62a25, 0xe6d8ea56, 0x43997828, 0x37691c41, 0x92288e3f, 0x78064e4c, 0xdd47dc32,
        0xc76580d9, 0x622412a7, 0x880ad2d4, 0x2d4b40aa, 0x59bb24c3, 0xfcfab6bd, 0x16d476ce, 0xb395e4b0,
        0xff34be1c, 0x5a752c62, 0xb05bec11, 0x151a7e6f, 0x61ea1a06, 0xc4ab8878, 0x2e85480b, 0x8bc4da75,
        0xb7c7fd53, 0x12866f2d, 0xf8a8af5e, 0x5de93d20, 0x29195949, 0x8c58cb37, 0x66760b44, 0xc337993a,
        0x8f96c396, 0x2ad751e8, 0xc0f9919b, 0x65b803e5, 0x1148678c, 0xb409f5f2, 0x5e273581, 0xfb66a7ff,
        0x26217bcd, 0x8360e9b3, 0x694e29c0, 0xcc0fbbbe, 0xb8ffdfd7, 0x1dbe4da9, 0xf7908dda, 0x52d11fa4,
        0x1e704508, 0xbb31d776, 0x511f1705, 0xf45e857b, 0x80aee112, 0x25ef736c, 0xcfc1b31f, 0x6a802161,
        0x56830647, 0xf3c29439, 0x19ec544a, 0xbcadc634, 0xc85da25d, 0x6d1c3023, 0x8732f050, 0x2273622e,
        0x6ed23882, 0xcb93aafc, 0x21bd6a8f, 0x84fcf8f1, 0xf00c9c98, 0x554d0ee6, 0xbf63ce95, 0x1a225ceb,
        0x8b277743, 0x2e66e53d, 0xc448254e, 0x6109b730, 0x15f9d359, 0xb0b84127, 0x5a968154, 0xffd7132a,
        0xb3764986, 0x1637dbf8, 0xfc191b8b, 0x595889f5, 0x2da8ed9c, 0x88e97fe2, 0x62c7bf91, 0xc7862def,
        0xfb850ac9, 0x5ec498b7, 0xb4ea58c4, 0x11abcaba, 0x655baed3, 0xc01a3cad, 0x2a34fcde, 0x8f756ea0,
        0xc3d4340c, 0x6695a672, 0x8cbb6601, 0x29faf47f, 0x5d0a9016, 0xf84b0268, 0x1265c21b, 0xb7245065,
        0x6a638c57, 0xcf221e29, 0x250cde5a, 0x804d4c24, 0xf4bd284d, 0x51fcba33, 0xbbd27a40, 0x1e93e83e,
        0x5232b292, 0xf77320ec, 0x1d5de09f, 0xb81c72e1, 0xccec1688, 0x69ad84f6, 0x83834485, 0x26c2d6fb,
        0x1ac1f1dd, 0xbf8063a3, 0x55aea3d0, 0xf0ef31ae, 0x841f55c7, 0x215ec7b9, 0xcb7007ca, 0x6e3195b4,
        0x2290cf18, 0x87d15d66, 0x6dff9d15, 0xc8be0f6b, 0xbc4e6b02, 0x190ff97c, 0xf321390f, 0x5660ab71,
        0x4c42f79a, 0xe90365e4, 0x032da597, 0xa66c37e9, 0xd29c5380, 0x77ddc1fe, 0x9df3018d, 0x38b293f3,
        0x7413c95f, 0xd1525b21, 0x3b7c9b52, 0x9e3d092c, 0xeacd6d45, 0x4f8cff3b, 0xa5a23f48, 0x00e3ad36,
        0x3ce08a10, 0x99a1186e, 0x738fd81d, 0xd6ce4a63, 0xa23e2e0a, 0x077fbc74, 0xed517c07, 0x4810ee79,
        0x04b1b4d5, 0xa1f026ab, 0x4bdee6d8, 0xee9f74a6, 0x9a6f10cf, 0x3f2e82b1, 0xd50042c2, 0x7041d0bc,
        0xad060c8e, 0x08479ef0, 0xe2695e83, 0x4728ccfd, 0x33d8a894, 0x96993aea, 0x7cb7fa99, 0xd9f668e7,
        0x9557324b, 0x3016a035, 0xda386046, 0x7f79f238, 0x0b899651, 0xaec8042f, 0x44e6c45c, 0xe1a75622,
        0xdda47104, 0x78e5e37a, 0x92cb2309, 0x378ab177, 0x437ad51e, 0xe63b4760, 0x0c158713, 0xa954156d,
        0xe5f54fc1, 0x40b4ddbf, 0xaa9a1dcc, 0x0fdb8fb2, 0x7b2bebdb, 0xde6a79a5, 0x3444b9d6, 0x91052ba8,
    },
    {
        0x00000000, 0xdd45aab8, 0xbf672381, 0x62228939, 0x7b2231f3, 0xa6679b4b, 0xc4451272, 0x1900b8ca,
        0xf64463e6, 0x2b01c95e, 0x49234067, 0x9466eadf, 0x8d665215, 0x5023f8ad, 0x32017194, 0xef44db2c,
        0xe964b13d, 0x34211b85, 0x560392bc, 0x8b463804, 0x924680ce, 0x4f032a76, 0x2d21a34f, 0xf06409f7,
        0x1f20d2db, 0xc2657863, 0xa047f15a, 0x7d025be2, 0x6402e328, 0xb9474990, 0xdb65c0a9, 0x06206a11,
        0xd725148b, 0x0a60be33, 0x6842370a, 0xb5079db2, 0xac072578, 0x71428fc0, 0x136006f9, 0xce25ac41,
        0x2161776d, 0xfc24ddd5, 0x9e0654ec, 0x4343fe54, 0x5a43469e, 0x8706ec26, 0xe524651f, 0x3861cfa7,
        0x3e41a5b6, 0xe3040f0e, 0x81268637, 0x5c632c8f, 0x45639445, 0x98263efd, 0xfa04b7c4, 0x27411d7c,
        0xc805c650, 0x15406ce8, 0x7762e5d1, 0xaa274f69, 0xb327f7a3, 0x6e625d1b, 0x0c40d422, 0xd1057e9a,
        0xaba65fe7, 0x76e3f55f, 0x14c17c66, 0xc984d6de, 0xd0846e14, 0x0dc1c4ac, 0x6fe34d95, 0xb2a6e72d,
        0x5de23c01, 0x80a796b9, 0xe2851f80, 0x3fc0b538, 0x26c00df2, 0xfb85a74a, 0x99a72e73, 0x44e284cb,
        0x42c2eeda, 0x9f874462, 0xfda5cd5b, 0x20e067e3, 0x39e0df29, 0xe4a57591, 0x8687fca8, 0x5bc25610,
        0xb4868d3c, 0x69c32784, 0x0be1aebd, 0xd6a40405, 0xcfa4bccf, 0x12e11677, 0x70c39f4e, 0xad8635f6,
        0x7c834b6c, 0xa1c6e1d4, 0xc3e468ed, 0x1ea1c255, 0x07a17a9f, 0xdae4d027, 0xb8c6591e, 0x6583f3a6,
        0x8ac7288a, 0x57828232, 0x35a00b0b, 0xe8e5a1b3, 0xf1e51979, 0x2ca0b3c1, 0x4e823af8, 0x93c79040,
        0x95e7fa51, 0x48a250e9, 0x2a80d9d0, 0xf7c57368, 0xeec5cba2, 0x3380611a, 0x51a2e823, 0x8ce7429b,
        0x63a399b7, 0xbee6330f, 0xdcc4ba36, 0x0181108e, 0x1881a844, 0xc5c402fc, 0xa7e68bc5, 0x7aa3217d,
        0x52a0c93f, 0x8fe56387, 0xedc7eabe, 0x30824006, 0x2982f8cc, 0xf4c75274, 0x96e5db4d, 0x4ba071f5,
        0xa4e4aad9, 0x79a10061, 0x1b838958, 0xc6c623e0, 0xdfc69b2a, 0x02833192, 0x60a1b8ab, 0xbde41213,
        0xbbc47802, 0x6681d2ba, 0x04a35b83, 0xd9e6f13b, 0xc0e649f1, 0x1da3e349, 0x7f816a70, 0xa2c4c0c8,
        0x4d801be4, 0x90c5b15c, 0xf2e73865, 0x2fa292dd, 0x36a22a17, 0xebe780af, 0x89c50996, 0x5480a32e,
        0x8585ddb4, 0x58c0770c, 0x3ae2fe35, 0xe7a7548d, 0xfea7ec47, 0x23e246ff, 0x41c0cfc6, 0x9c85657e,
        0x73c1be52, 0xae8414ea, 0xcca69dd3, 0x11e3376b, 0x08e38fa1, 0xd5a62519, 0xb784ac20, 0x6ac10698,
        0x6ce16c89, 0xb1a4c631, 0xd3864f08, 0x0ec3e5b0, 0x17c35d7a, 0xca86f7c2, 0xa8a47efb, 0x75e1d443,
        0x9aa50f6f, 0x47e0a5d7, 0x25c22cee, 0xf8878656, 0xe1873e9c, 0x3cc29424, 0x5ee01d1d, 0x83a5b7a5,
        0xf90696d8, 0x24433c60, 0x4661b559, 0x9b241fe1, 0x8224a72b, 0x5f610d93, 0x3d4384aa, 0xe0062e12,
        0x0f42f53e, 0xd2075f86, 0xb025d6bf, 0x6d607c07, 0x7460c4cd, 0xa9256e75, 0xcb07e74c, 0x16424df4,
        0x106227e5, 0xcd278d5d, 0xaf050464, 0x7240aedc, 0x6b401616, 0xb605bcae, 0xd4273597, 0x09629f2f,
        0xe6264403, 0x3b63eebb, 0x59416782, 0x8404cd3a, 0x9d0475f0, 0x4041df48, 0x22635671, 0xff26fcc9,
        0x2e238253, 0xf36628eb, 0x9144a1d2, 0x4c010b6a, 0x5501b3a0, 0x88441918, 0xea669021, 0x37233a99,
        0xd867e1b5, 0x05224b0d, 0x6700c234, 0xba45688c, 0xa345d046, 0x7e007afe, 0x1c22f3c7, 0xc167597f,
        0xc747336e, 0x1a0299d6, 0x782010ef, 0xa565ba57, 0xbc65029d, 0x6120a825, 0x0302211c, 0xde478ba4,
        0x31035088, 0xec46fa30, 0x8e647309, 0x5321d9b1, 0x4a21617b, 0x9764cbc3, 0xf54642fa, 0x2803e842,
    },
    {
        0x00000000, 0x38116fac, 0x7022df58, 0x4833b0f4, 0xe045beb0, 0xd854d11c, 0x906761e8, 0xa8760e44,
        0xc5670b91, 0xfd76643d, 0xb545d4c9, 0x8d54bb65, 0x2522b521, 0x1d33da8d, 0x55006a79, 0x6d1105d5,
        0x8f2261d3, 0xb7330e7f, 0xff00be8b, 0xc711d127, 0x6f67df63, 0x5776b0cf, 0x1f45003b, 0x27546f97,
        0x4a456a42, 0x725405ee, 0x3a67b51a, 0x0276dab6, 0xaa00d4f2, 0x9211bb5e, 0xda220baa, 0xe2336406,
        0x1ba8b557, 0x23b9dafb, 0x6b8a6a0f, 0x539b05a3, 0xfbed0be7, 0xc3fc644b, 0x8bcfd4bf, 0xb3debb13,
        0xdecfbec6, 0xe6ded16a, 0xaeed619e, 0x96fc0e32, 0x3e8a0076, 0x069b6fda, 0x4ea8df2e, 0x76b9b082,
        0x948ad484, 0xac9bbb28, 0xe4a80bdc, 0xdcb96470, 0x74cf6a34, 0x4cde0598, 0x04edb56c, 0x3cfcdac0,
        0x51eddf15, 0x69fcb0b9, 0x21cf004d, 0x19de6fe1, 0xb1a861a5, 0x89b90e09, 0xc18abefd, 0xf99bd151,
        0x37516aae, 0x0f400502, 0x4773b5f6, 0x7f62da5a, 0xd714d41e, 0xef05bbb2, 0xa7360b46, 0x9f2764ea,
        0xf236613f, 0xca270e93, 0x8214be67, 0xba05d1cb, 0x1273df8f, 0x2a62b023, 0x625100d7, 0x5a406f7b,
        0xb8730b7d, 0x806264d1, 0xc851d425, 0xf040bb89, 0x5836b5cd, 0x6027da61, 0x28146a95, 0x10050539,
        0x7d1400ec, 0x45056f40, 0x0d36dfb4, 0x3527b018, 0x9d51be5c, 0xa540d1f0, 0xed736104, 0xd5620ea8,
        0x2cf9dff9, 0x14e8b055, 0x5cdb00a1, 0x64ca6f0d, 0xccbc6149, 0xf4ad0ee5, 0xbc9ebe11, 0x848fd1bd,
        0xe99ed468, 0xd18fbbc4, 0x99bc0b30, 0xa1ad649c, 0x09db6ad8, 0x31ca0574, 0x79f9b580, 0x41e8da2c,
        0xa3dbbe2a, 0x9bcad186, 0xd3f96172, 0xebe80ede, 0x439e009a, 0x7b8f6f36, 0x33bcdfc2, 0x0badb06e,
        0x66bcb5bb, 0x5eadda17, 0x169e6ae3, 0x2e8f054f, 0x86f90b0b, 0xbee864a7, 0xf6dbd453, 0xcecabbff,
        0x6ea2d55c, 0x56b3baf0, 0x1e800a04, 0x269165a8, 0x8ee76bec, 0xb6f60440, 0xfec5b4b4, 0xc6d4db18,
        0xabc5decd, 0x93d4b161, 0xdbe70195, 0xe3f66e39, 0x4b80607d, 0x73910fd1, 0x3ba2bf25, 0x03b3d089,
        0xe180b48f, 0xd991db23, 0x91a26bd7, 0xa9b3047b, 0x01c50a3f, 0x39d46593, 0x71e7d567, 0x49f6bacb,
        0x24e7bf1e, 0x1cf6d0b2, 0x54c56046, 0x6cd40fea, 0xc4a201ae, 0xfcb36e02, 0xb480def6, 0x8c91b15a,
        0x750a600b, 0x4d1b0fa7, 0x0528bf53, 0x3d39d0ff, 0x954fdebb, 0xad5eb117, 0xe56d01e3, 0xdd7c6e4f,
        0xb06d6b9a, 0x887c0436, 0xc04fb4c2, 0xf85edb6e, 0x5028d52a, 0x6839ba86, 0x200a0a72, 0x181b65de,
        0xfa2801d8, 0xc2396e74, 0x8a0ade80, 0xb21bb12c, 0x1a6dbf68, 0x227cd0c4, 0x6a4f6030, 0x525e0f9c,
        0x3f4f0a49, 0x075e65e5, 0x4f6dd511, 0x777cbabd, 0xdf0ab4f9, 0xe71bdb55, 0xaf286ba1, 0x9739040d,
        0x59f3bff2, 0x61e2d05e, 0x29d160aa, 0x11c00f06, 0xb9b60142, 0x81a76eee, 0xc994de1a, 0xf185b1b6,
        0x9c94b463, 0xa485dbcf, 0xecb66b3b, 0xd4a70497, 0x7cd10ad3, 0x44c0657f, 0x0cf3d58b, 0x34e2ba27,
        0xd6d1de21, 0xeec0b18d, 0xa6f30179, 0x9ee26ed5, 0x36946091, 0x0e850f3d, 0x46b6bfc9, 0x7ea7d065,
        0x13b6d5b0, 0x2ba7ba1c, 0x63940ae8, 0x5b856544, 0xf3f36b00, 0xcbe204ac, 0x83d1b458, 0xbbc0dbf4,
        0x425b0aa5, 0x7a4a6509, 0x3279d5fd, 0x0a68ba51, 0xa21eb415, 0x9a0fdbb9, 0xd23c6b4d, 0xea2d04e1,
        0x873c0134, 0xbf2d6e98, 0xf71ede6c, 0xcf0fb1c0, 0x6779bf84, 0x5f68d028, 0x175b60dc, 0x2f4a0f70,
        0xcd796b76, 0xf56804da, 0xbd5bb42e, 0x854adb82, 0x2d3cd5c6, 0x152dba6a, 0x5d1e0a9e, 0x650f6532,
        0x081e60e7, 0x300f0f4b, 0x783cbfbf, 0x402dd013, 0xe85bde57, 0xd04ab1fb, 0x9879010f, 0xa0686ea3,
    },
    {
        0x00000000, 0xef306b19, 0xdb8ca0c3, 0x34bccbda, 0xb2f53777, 0x5dc55c6e, 0x697997b4, 0x8649fcad,
        0x6006181f, 0x8f367306, 0xbb8ab8dc, 0x54bad3c5, 0xd2f32f68, 0x3dc34471, 0x097f8fab, 0xe64fe4b2,
        0xc00c303e, 0x2f3c5b27, 0x1b8090fd, 0xf4b0fbe4, 0x72f90749, 0x9dc96c50, 0xa975a78a, 0x4645cc93,
        0xa00a2821, 0x4f3a4338, 0x7b8688e2, 0x94b6e3fb, 0x12ff1f56, 0xfdcf744f, 0xc973bf95, 0x2643d48c,
        0x85f4168d, 0x6ac47d94, 0x5e78b64e, 0xb148dd57, 0x370121fa, 0xd8314ae3, 0xec8d8139, 0x03bdea20,
        0xe5f20e92, 0x0ac2658b, 0x3e7eae51, 0xd14ec548, 0x570739e5, 0xb83752fc, 0x8c8b9926, 0x63bbf23f,
        0x45f826b3, 0xaac84daa, 0x9e748670, 0x7144ed69, 0xf70d11c4, 0x183d7add, 0x2c81b107, 0xc3b1da1e,
        0x25fe3eac, 0xcace55b5, 0xfe729e6f, 0x1142f576, 0x970b09db, 0x783b62c2, 0x4c87a918, 0xa3b7c201,
        0x0e045beb, 0xe13430f2, 0xd588fb28, 0x3ab89031, 0xbcf16c9c, 0x53c10785, 0x677dcc5f, 0x884da746,
        0x6e0243f4, 0x813228ed, 0xb58ee337, 0x5abe882e, 0xdcf77483, 0x33c71f9a, 0x077bd440, 0xe84bbf59,
        0xce086bd5, 0x213800cc, 0x1584cb16, 0xfab4a00f, 0x7cfd5ca2, 0x93cd37bb, 0xa771fc61, 0x48419778,
        0xae0e73ca, 0x413e18d3, 0x7582d309, 0x9ab2b810, 0x1cfb44bd, 0xf3cb2fa4, 0xc777e47e, 0x28478f67,
        0x8bf04d66, 0x64c0267f, 0x507ceda5, 0xbf4c86bc, 0x39057a11, 0xd6351108, 0xe289dad2, 0x0db9b1cb,
        0xebf65579, 0x04c63e60, 0x307af5ba, 0xdf4a9ea3, 0x5903620e, 0xb6330917, 0x828fc2cd, 0x6dbfa9d4,
        0x4bfc7d58, 0xa4cc1641, 0x9070dd9b, 0x7f40b682, 0xf9094a2f, 0x16392136, 0x2285eaec, 0xcdb581f5,
        0x2bfa6547, 0xc4ca0e5e, 0xf076c584, 0x1f46ae9d, 0x990f5230, 0x763f3929, 0x4283f2f3, 0xadb399ea,
        0x1c08b7d6, 0xf338dccf, 0xc7841715, 0x28b47c0c, 0xaefd80a1, 0x41cdebb8, 0x75712062, 0x9a414b7b,
        0x7c0eafc9, 0x933ec4d0, 0xa7820f0a, 0x48b26413, 0xcefb98be, 0x21cbf3a7, 0x1577387d, 0xfa475364,
        0xdc0487e8, 0x3334ecf1, 0x0788272b, 0xe8b84c32, 0x6ef1b09f, 0x81c1db86, 0xb57d105c, 0x5a4d7b45,
        0xbc029ff7, 0x5332f4ee, 0x678e3f34, 0x88be542d, 0x0ef7a880, 0xe1c7c399, 0xd57b0843, 0x3a4b635a,
        0x99fca15b, 0x76ccca42, 0x42700198, 0xad406a81, 0x2b09962c, 0xc439fd35, 0xf08536ef, 0x1fb55df6,
        0xf9fab944, 0x16cad25d, 0x22761987, 0xcd46729e, 0x4b0f8e33, 0xa43fe52a, 0x90832ef0, 0x7fb345e9,
        0x59f09165, 0xb6c0fa7c, 0x827c31a6, 0x6d4c5abf, 0xeb05a612, 0x0435cd0b, 0x308906d1, 0xdfb96dc8,
        0x39f6897a, 0xd6c6e263, 0xe27a29b9, 0x0d4a42a0, 0x8b03be0d, 0x6433d514, 0x508f1ece, 0xbfbf75d7,
        0x120cec3d, 0xfd3c8724, 0xc9804cfe, 0x26b027e7, 0xa0f9db4a, 0x4fc9b053, 0x7b757b89, 0x94451090,
        0x720af422, 0x9d3a9f3b, 0xa98654e1, 0x46b63ff8, 0xc0ffc355, 0x2fcfa84c, 0x1b736396, 0xf443088f,
        0xd200dc03, 0x3d30b71a, 0x098c7cc0, 0xe6bc17d9, 0x60f5eb74, 0x8fc5806d, 0xbb794bb7, 0x544920ae,
        0xb206c41c, 0x5d36af05, 0x698a64df, 0x86ba0fc6, 0x00f3f36b, 0xefc39872, 0xdb7f53a8, 0x344f38b1,
        0x97f8fab0, 0x78c891a9, 0x4c745a73, 0xa344316a, 0x250dcdc7, 0xca3da6de, 0xfe816d04, 0x11b1061d,
        0xf7fee2af, 0x18ce89b6, 0x2c72426c, 0xc3422975, 0x450bd5d8, 0xaa3bbec1, 0x9e87751b, 0x71b71e02,
        0x57f4ca8e, 0xb8c4a197, 0x8c786a4d, 0x63480154, 0xe501fdf9, 0x0a3196e0, 0x3e8d5d3a, 0xd1bd3623,
        0x37f2d291, 0xd8c2b988, 0xec7e7252, 0x034e194b, 0x8507e5e6, 0x6a378eff, 0x5e8b4525, 0xb1bb2e3c,
    },
    {
        0x00000000, 0x68032cc8, 0xd0065990, 0xb8057558, 0xa5e0c5d1, 0xcde3e919, 0x75e69c41, 0x1de5b089,
        0x4e2dfd53, 0x262ed19b, 0x9e2ba4c3, 0xf628880b, 0xebcd3882, 0x83ce144a, 0x3bcb6112, 0x53c84dda,
        0x9c5bfaa6, 0xf458d66e, 0x4c5da336, 0x245e8ffe, 0x39bb3f77, 0x51b813bf, 0xe9bd66e7, 0x81be4a2f,
        0xd27607f5, 0xba752b3d, 0x02705e65, 0x6a7372ad, 0x7796c224, 0x1f95eeec, 0xa7909bb4, 0xcf93b77c,
        0x3d5b83bd, 0x5558af75, 0xed5dda2d, 0x855ef6e5, 0x98bb466c, 0xf0b86aa4, 0x48bd1ffc, 0x20be3334,
        0x73767eee, 0x1b755226, 0xa370277e, 0xcb730bb6, 0xd696bb3f, 0xbe9597f7, 0x0690e2af, 0x6e93ce67,
        0xa100791b, 0xc90355d3, 0x7106208b, 0x19050c43, 0x04e0bcca, 0x6ce39002, 0xd4e6e55a, 0xbce5c992,
        0xef2d8448, 0x872ea880, 0x3f2bddd8, 0x5728f110, 0x4acd4199, 0x22ce6d51, 0x9acb1809, 0xf2c834c1,
        0x7ab7077a, 0x12b42bb2, 0xaab15eea, 0xc2b27222, 0xdf57c2ab, 0xb754ee63, 0x0f519b3b, 0x6752b7f3,
        0x349afa29, 0x5c99d6e1, 0xe49ca3b9, 0x8c9f8f71, 0x917a3ff8, 0xf9791330, 0x417c6668, 0x297f4aa0,
        0xe6ecfddc, 0x8eefd114, 0x36eaa44c, 0x5ee98884, 0x430c380d, 0x2b0f14c5, 0x930a619d, 0xfb094d55,
        0xa8c1008f, 0xc0c22c47, 0x78c7591f, 0x10c475d7, 0x0d21c55e, 0x6522e996, 0xdd279cce, 0xb524b006,
        0x47ec84c7, 0x2fefa80f, 0x97eadd57, 0xffe9f19f, 0xe20c4116, 0x8a0f6dde, 0x320a1886, 0x5a09344e,
        0x09c17994, 0x61c2555c, 0xd9c72004, 0xb1c40ccc, 0xac21bc45, 0xc422908d, 0x7c27e5d5, 0x1424c91d,
        0xdbb77e61, 0xb3b452a9, 0x0bb127f1, 0x63b20b39, 0x7e57bbb0, 0x16549778, 0xae51e220, 0xc652cee8,
        0x959a8332, 0xfd99affa, 0x459cdaa2, 0x2d9ff66a, 0x307a46e3, 0x58796a2b, 0xe07c1f73, 0x887f33bb,
        0xf56e0ef4, 0x9d6d223c, 0x25685764, 0x4d6b7bac, 0x508ecb25, 0x388de7ed, 0x808892b5, 0xe88bbe7d,
        0xbb43f3a7, 0xd340df6f, 0x6b45aa37, 0x034686ff, 0x1ea33676, 0x76a01abe, 0xcea56fe6, 0xa6a6432e,
        0x6935f452, 0x0136d89a, 0xb933adc2, 0xd130810a, 0xccd53183, 0xa4d61d4b, 0x1cd36813, 0x74d044db,
        0x27180901, 0x4f1b25c9, 0xf71e5091, 0x9f1d7c59, 0x82f8ccd0, 0xeafbe018, 0x52fe9540, 0x3afdb988,
        0xc8358d49, 0xa036a181, 0x1833d4d9, 0x7030f811, 0x6dd54898, 0x05d66450, 0xbdd31108, 0xd5d03dc0,
        0x8618701a, 0xee1b5cd2, 0x561e298a, 0x3e1d0542, 0x23f8b5cb, 0x4bfb9903, 0xf3feec5b, 0x9bfdc093,
        0x546e77ef, 0x3c6d5b27, 0x84682e7f, 0xec6b02b7, 0xf18eb23e, 0x998d9ef6, 0x2188ebae, 0x498bc766,
        0x1a438abc, 0x7240a674, 0xca45d32c, 0xa246ffe4, 0xbfa34f6d, 0xd7a063a5, 0x6fa516fd, 0x07a63a35,
        0x8fd9098e, 0xe7da2546, 0x5fdf501e, 0x37dc7cd6, 0x2a39cc5f, 0x423ae097, 0xfa3f95cf, 0x923cb907,
        0xc1f4f4dd, 0xa9f7d815, 0x11f2ad4d, 0x79f18185, 0x6414310c, 0x0c171dc4, 0xb412689c, 0xdc114454,
        0x1382f328, 0x7b81dfe0, 0xc384aab8, 0xab878670, 0xb66236f9, 0xde611a31, 0x66646f69, 0x0e6743a1,
        0x5daf0e7b, 0x35ac22b3, 0x8da957eb, 0xe5aa7b23, 0xf84fcbaa, 0x904ce762, 0x2849923a, 0x404abef2,
        0xb2828a33, 0xda81a6fb, 0x6284d3a3, 0x0a87ff6b, 0x17624fe2, 0x7f61632a, 0xc7641672, 0xaf673aba,
        0xfcaf7760, 0x94ac5ba8, 0x2ca92ef0, 0x44aa0238, 0x594fb2b1, 0x314c9e79, 0x8949eb21, 0xe14ac7e9,
        0x2ed97095, 0x46da5c5d, 0xfedf2905, 0x96dc05cd, 0x8b39b544, 0xe33a998c, 0x5b3fecd4, 0x333cc01c,
        0x60f48dc6, 0x08f7a10e, 0xb0f2d456, 0xd8f1f89e, 0xc5144817, 0xad1764df, 0x15121187, 0x7d113d4f,
    },
    {
        0x00000000, 0x493c7d27, 0x9278fa4e, 0xdb448769, 0x211d826d, 0x6821ff4a, 0xb3657823, 0xfa590504,
        0x423b04da, 0x0b0779fd, 0xd043fe94, 0x997f83b3, 0x632686b7, 0x2a1afb90, 0xf15e7cf9, 0xb86201de,
        0x847609b4, 0xcd4a7493, 0x160ef3fa, 0x5f328edd, 0xa56b8bd9, 0xec57f6fe, 0x37137197, 0x7e2f0cb0,
        0xc64d0d6e, 0x8f717049, 0x5435f720, 0x1d098a07, 0xe7508f03, 0xae6cf224, 0x7528754d, 0x3c14086a,
        0x0d006599, 0x443c18be, 0x9f789fd7, 0xd644e2f0, 0x2c1de7f4, 0x65219ad3, 0xbe651dba, 0xf759609d,
        0x4f3b6143, 0x06071c64, 0xdd439b0d, 0x947fe62a, 0x6e26e32e, 0x271a9e09, 0xfc5e1960, 0xb5626447,
        0x89766c2d, 0xc04a110a, 0x1b0e9663, 0x5232eb44, 0xa86bee40, 0xe1579367, 0x3a13140e, 0x732f6929,
        0xcb4d68f7, 0x827115d0, 0x593592b9, 0x1009ef9e, 0xea50ea9a, 0xa36c97bd, 0x782810d4, 0x31146df3,
        0x1a00cb32, 0x533cb615, 0x8878317c, 0xc1444c5b, 0x3b1d495f, 0x72213478, 0xa965b311, 0xe059ce36,
        0x583bcfe8, 0x1107b2cf, 0xca4335a6, 0x837f4881, 0x79264d85, 0x301a30a2, 0xeb5eb7cb, 0xa262caec,
        0x9e76c286, 0xd74abfa1, 0x0c0e38c8, 0x453245ef, 0xbf6b40eb, 0xf6573dcc, 0x2d13baa5, 0x642fc782,
        0xdc4dc65c, 0x9571bb7b, 0x4e353c12, 0x07094135, 0xfd504431, 0xb46c3916, 0x6f28be7f, 0x2614c358,
        0x1700aeab, 0x5e3cd38c, 0x857854e5, 0xcc4429c2, 0x361d2cc6, 0x7f2151e1, 0xa465d688, 0xed59abaf,
        0x553baa71, 0x1c07d756, 0xc743503f, 0x8e7f2d18, 0x7426281c, 0x3d1a553b, 0xe65ed252, 0xaf62af75,
        0x9376a71f, 0xda4ada38, 0x010e5d51, 0x48322076, 0xb26b2572, 0xfb575855, 0x2013df3c, 0x692fa21b,
        0xd14da3c5, 0x9871dee2, 0x4335598b, 0x0a0924ac, 0xf05021a8, 0xb96c5c8f, 0x6228dbe6, 0x2b14a6c1,
        0x34019664, 0x7d3deb43, 0xa6796c2a, 0xef45110d, 0x151c1409, 0x5c20692e, 0x8764ee47, 0xce589360,
        0x763a92be, 0x3f06ef99, 0xe44268f0, 0xad7e15d7, 0x572710d3, 0x1e1b6df4, 0xc55fea9d, 0x8c6397ba,
        0xb0779fd0, 0xf94be2f7, 0x220f659e, 0x6b3318b9, 0x916a1dbd, 0xd856609a, 0x0312e7f3, 0x4a2e9ad4,
        0xf24c9b0a, 0xbb70e62d, 0x60346144, 0x29081c63, 0xd3511967, 0x9a6d6440, 0x4129e329, 0x08159e0e,
        0x3901f3fd, 0x703d8eda, 0xab7909b3, 0xe2457494, 0x181c7190, 0x51200cb7, 0x8a648bde, 0xc358f6f9,
        0x7b3af727, 0x32068a00, 0xe9420d69, 0xa07e704e, 0x5a27754a, 0x131b086d, 0xc85f8f04, 0x8163f223,
        0xbd77fa49, 0xf44b876e, 0x2f0f0007, 0x66337d20, 0x9c6a7824, 0xd5560503, 0x0e12826a, 0x472eff4d,
        0xff4cfe93, 0xb67083b4, 0x6d3404dd, 0x240879fa, 0xde517cfe, 0x976d01d9, 0x4c2986b0, 0x0515fb97,
        0x2e015d56, 0x673d2071, 0xbc79a718, 0xf545da3f, 0x0f1cdf3b, 0x4620a21c, 0x9d642575, 0xd4585852,
        0x6c3a598c, 0x250624ab, 0xfe42a3c2, 0xb77edee5, 0x4d27dbe1, 0x041ba6c6, 0xdf5f21af, 0x96635c88,
        0xaa7754e2, 0xe34b29c5, 0x380faeac, 0x7133d38b, 0x8b6ad68f, 0xc256aba8, 0x19122cc1, 0x502e51e6,
        0xe84c5038, 0xa1702d1f, 0x7a34aa76, 0x3308d751, 0xc951d255, 0x806daf72, 0x5b29281b, 0x1215553c,
        0x230138cf, 0x6a3d45e8, 0xb179c281, 0xf845bfa6, 0x021cbaa2, 0x4b20c785, 0x906440ec, 0xd9583dcb,
        0x613a3c15, 0x28064132, 0xf342c65b, 0xba7ebb7c, 0x4027be78, 0x091bc35f, 0xd25f4436, 0x9b633911,
        0xa777317b, 0xee4b4c5c, 0x350fcb35, 0x7c33b612, 0x866ab316, 0xcf56ce31, 0x14124958, 0x5d2e347f,
        0xe54c35a1, 0xac704886, 0x7734cfef, 0x3e08b2c8, 0xc451b7cc, 0x8d6dcaeb, 0x56294d82, 0x1f1530a5,
    }
};

/* Slicing-by-8; vmax_crc32c uses the CRC32C instructions of ARMv8 and SSE4.2 when the compiler or the CPU has them. */
static inline uint32_t vmax_crc32c_portable(const uint8_t *p, size_t n, uint32_t seed) {
    const uint32_t (*t)[256] = vmax_crc32c_table;
    uint32_t v = ~seed;
    for (; n >= 8; p += 8, n -= 8) {
        v ^= (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
        v = t[7][v & 255] ^ t[6][v >> 8 & 255] ^ t[5][v >> 16 & 255] ^ t[4][v >> 24] ^ t[3][p[4]] ^ t[2][p[5]] ^
            t[1][p[6]] ^ t[0][p[7]];
    }
    while (n--) v = t[0][(v ^ *p++) & 255] ^ v >> 8;
    return ~v;
}

#if defined(__ARM_FEATURE_CRC32) && !defined(__ARM_BIG_ENDIAN)
#include <arm_acle.h>
#elif defined(__x86_64__) && defined(__GNUC__)
#include <nmmintrin.h>
__attribute__((target("sse4.2"))) static inline uint32_t vmax_crc32c_sse42(const uint8_t *p, size_t n, uint32_t seed) {
    uint64_t v = ~seed, w;
    for (; n >= 8; p += 8, n -= 8) {
        memcpy(&w, p, 8);
        v = _mm_crc32_u64(v, w);
    }
    while (n--) v = _mm_crc32_u8((uint32_t)v, *p++);
    return ~(uint32_t)v;
}
#endif

static inline uint32_t vmax_crc32c(const uint8_t *p, size_t n, uint32_t seed) {
#if defined(__ARM_FEATURE_CRC32) && !defined(__ARM_BIG_ENDIAN)
    uint32_t v = ~seed;
    uint64_t w;
    for (; n >= 8; p += 8, n -= 8) {
        memcpy(&w, p, 8);
        v = __crc32cd(v, w);
    }
    while (n--) v = __crc32cb(v, *p++);
    return ~v;
#elif defined(__x86_64__) && defined(__GNUC__)
#ifndef __SSE4_2__
    if (!__builtin_cpu_supports("sse4.2")) return vmax_crc32c_portable(p, n, seed);
#endif
    return vmax_crc32c_sse42(p, n, seed);
#else
    return vmax_crc32c_portable(p, n, seed);
#endif
}

static inline int vmax_length(const uint8_t *p, size_t n, size_t *at, uint32_t *value) {
    uint64_t v = 0;
    for (unsigned shift = 0; shift <= 28 && *at < n; shift += 7) {
        unsigned byte = p[(*at)++];
        v |= (uint64_t)(byte & 127u) << shift;
        if (v > VMAX_LIMIT) return 0;
        if (!(byte & 128u)) { *value = (uint32_t)v; return 1; }
    }
    return 0;
}

static inline size_t vmax_put_length(uint8_t *p, uint32_t v) {
    size_t n = 0;
    do {
        unsigned low = v & 127u;
        v >>= 7;
        p[n++] = (uint8_t)(low | (v ? 128u : 0u));
    } while (v);
    return n;
}

/* Start at offset zero. Returns 1 on success, 0 for malformed input.
 * Stop after more == 0. The caller checks the expected kind and record set. */
static inline int vmax_next(const uint8_t *file, size_t size, size_t *offset, vmax_record *out) {
    size_t pos = *offset;
    if (!file || size < 9 || memcmp(file, "VXC\032", 4)) return 0;
    if (!pos) pos = 4;
    if (pos < 4 || pos >= size) return 0;
    size_t start = pos;
    unsigned tag = file[pos++];
    vmax_record r;
    r.kind = tag >> 6;
    r.type = tag & 7;
    r.codec = (tag >> 3) & 3;
    r.more = (tag >> 5) & 1;
    if (r.kind < 2 || r.kind != file[4] >> 6 || r.type > VMAX_MASK || r.codec > VMAX_LZFSE) return 0;
    uint32_t stored = 0;
    if (r.more && !vmax_length(file, size, &pos, &stored)) return 0;
    r.decoded_size = VMAX_UNKNOWN_SIZE;
    if (r.codec && (r.more || r.type != VMAX_META)) {
        if (!vmax_length(file, size, &pos, &r.decoded_size)) return 0;
    } else if (r.codec == VMAX_LZ4) return 0;
    if (size - pos < 4) return 0;
    r.size = r.more ? stored : size - pos - 4;
    if (r.size > VMAX_LIMIT || r.size > size - pos - 4) return 0;
    if (!r.codec) r.decoded_size = (uint32_t)r.size;
    if (r.type == VMAX_NONE && (start != 4 || r.kind != VMAX_HISTORY || r.more || r.codec || r.size)) return 0;
    if (r.type == VMAX_META && r.kind != VMAX_CONTENTS) return 0;
    r.stored = file + pos;
    uint32_t crc = vmax_crc32c(file + start, pos - start, vmax_crc32c(r.stored, r.size, 0));
    pos += r.size;
    uint32_t stored_crc = (uint32_t)file[pos] | (uint32_t)file[pos+1] << 8 | (uint32_t)file[pos+2] << 16 |
                          (uint32_t)file[pos+3] << 24;
    pos += 4;
    if (!VMAX_CHECKSUM_OK(crc, stored_crc)) return 0;
    if (r.more && size - pos < 5) return 0;
    *offset = pos;
    *out = r;
    return 1;
}

/* Encode one record, excluding the file magic. Pass dst=NULL for the byte
 * count. Input and destination must not overlap. Returns zero on error. */
static inline size_t vmax_write_record(uint8_t *dst, size_t cap, const vmax_record *r) {
    uint8_t h[11];
    size_t n = 1;
    if (!r || r->kind < 2 || r->kind > 3 || r->type > VMAX_MASK || r->codec > VMAX_LZFSE ||
        r->more > 1 || r->size > VMAX_LIMIT || (r->size && !r->stored)) return 0;
    if (r->type == VMAX_NONE && (r->kind != VMAX_HISTORY || r->more || r->codec || r->size)) return 0;
    if (r->type == VMAX_META && r->kind != VMAX_CONTENTS) return 0;
    h[0] = (uint8_t)((r->kind << 6) | (r->more << 5) | (r->codec << 3) | r->type);
    if (r->more) n += vmax_put_length(h+n, (uint32_t)r->size);
    if (r->codec && (r->more || r->type != VMAX_META)) {
        if (r->decoded_size > VMAX_LIMIT) return 0;
        n += vmax_put_length(h+n, r->decoded_size);
    } else if (r->codec == VMAX_LZ4) return 0;
    size_t need = n + r->size + 4;
    if (!dst) return need;
    if (cap < need) return 0;
    memcpy(dst, h, n);
    if (r->size) memcpy(dst+n, r->stored, r->size);
    uint32_t crc = vmax_crc32c(h, n, vmax_crc32c(r->stored, r->size, 0));
    for (unsigned i = 0; i < 4; ++i) dst[n+r->size+i] = (uint8_t)(crc >> (8*i));
    return need;
}

/* Optional full codec on Apple platforms. Link libVXSceneBridge for these two
 * functions only. Input may be original, compact or a decoded binary plist.
 * 0: success, 1: invalid arguments, 2: invalid/unsupported object data.
 * On success release *out exactly once using vmax_release(). */
enum vmax_output { VMAX_ORIGINAL_FILE = 1, VMAX_COMPACT_FILE = 2, VMAX_BINARY_PLIST = 3 };
#ifdef __cplusplus
extern "C" {
#endif
int32_t vmax_convert(uint32_t kind, uint32_t output, const uint8_t *input, size_t length,
                     uint8_t **out, size_t *out_length);
void vmax_release(uint8_t *out);

/* Reader. Functions returning const char * return NULL on success and a
 * static English message on failure. Every pointer inside a result stays valid
 * until the matching *_free call. */

/* One tree type for binary property lists, JSON and CBOR. */
enum vmax_value_type {
    VMAX_NULL, VMAX_BOOL, VMAX_INT, VMAX_REAL, VMAX_DATE, VMAX_DATA, VMAX_STRING, VMAX_UID,
    VMAX_ARRAY, VMAX_DICT, VMAX_UNSIGNED, VMAX_NEGATIVE, VMAX_TAG, VMAX_SIMPLE, VMAX_UNDEFINED
};
typedef struct vmax_value vmax_value;
struct vmax_value {
    int type;
    unsigned width;      /* VMAX_INT: 1, 2, 4, 8 or 16 stored bytes, JSON 8, or 0 beyond int64; VMAX_REAL: 4 or 8 */
    uint64_t u, hi;      /* BOOL 0/1; INT low and high 64 bits; UID; CBOR argument, tag or simple value */
    double d;            /* REAL; DATE in seconds since 1 January 2001; JSON INT as the nearest double */
    size_t n;            /* bytes of DATA and STRING, items of ARRAY and SET, pairs of DICT, JSON INT text */
    const uint8_t *s;    /* DATA bytes, STRING as UTF-8 (not terminated), JSON INT as written */
    vmax_value *items;   /* ARRAY and SET items; DICT key i at 2i, value at 2i+1; TAG content */
};
const vmax_value *vmax_dict_get(const vmax_value *dict, const char *key);
const char *vmax_plist_read(const uint8_t *data, size_t size, vmax_value **root, void **owner);
const char *vmax_json_read(const uint8_t *data, size_t size, vmax_value **root, void **owner);
void vmax_owner_free(void *owner);

typedef struct {
    int64_t count, selected_count, extent_order;
    int64_t min[4], max[4], selected_min[4], selected_max[4], extent_min[4], extent_max[4]; /* x, y, z, w */
    int has_region, flat;
    int64_t region_min[3], region_max[3];
    int has_position_sum, has_extent_count, has_selected_position_sum;
    int64_t position_sum[3], extent_count, selected_position_sum[3];
} vmax_stats;

enum vmax_voxels_state { VMAX_VOXELS_ABSENT, VMAX_VOXELS_EMPTY, VMAX_VOXELS_SPAN };
enum vmax_mask_state { VMAX_MASK_ABSENT, VMAX_MASK_EMPTY, VMAX_MASK_PRESENT };
typedef struct {
    int64_t session, chunk, type;
    int voxels;                    /* vmax_voxels_state */
    uint32_t first, count;         /* first local Morton index and number of pairs */
    const uint8_t *bytes;          /* 2 * count interleaved layer and colour bytes */
    vmax_stats stats;
    int mask[2];                   /* occupied, deselected: vmax_mask_state */
    const uint8_t *mask_bytes[2];  /* 256 bytes when present */
    const uint8_t *extras;         /* CBOR value of the conversion extension, NULL when none */
    size_t extras_size;
} vmax_snapshot;

typedef struct {
    unsigned kind;                 /* VMAX_CONTENTS or VMAX_HISTORY */
    const vmax_value *metadata;    /* contents: object metadata dictionary; original snapshot objects
                                      show an empty snapshots array, as in the compact META record */
    const uint8_t *metadata_bytes; /* contents: the binary plist metadata came from, kept byte for byte (the META
                                      payload, or the whole original plist of a legacy object or one with no
                                      snapshots); NULL for an original object with snapshots */
    size_t metadata_size;
    int legacy;                    /* contents with object version 0-3: voxels in the chunk arrays */
    size_t snapshot_count;
    vmax_snapshot *snapshots;
    void *owner;
} vmax_object;

typedef struct { int64_t x, y, z; uint8_t layer, colour; } vmax_voxel;

const char *vmax_object_read(const uint8_t *data, size_t size, unsigned kind, vmax_object *out);
/* vmax_object_read for a buffer from malloc, which the object then owns instead of copying: it is freed with the
 * object, or before an error returns. */
const char *vmax_object_read_owned(uint8_t *data, size_t size, unsigned kind, vmax_object *out);
/* Like vmax_object_read and vmax_object_read_owned, with max_decoded bytes in place of the 1 GiB a history file may
 * inflate to. The app can write active histories past 1 GiB: a batch holds up to 100 sessions, and each saves the
 * chunks it touched. Contents stay limited to 1 GiB. */
const char *vmax_object_read_max(const uint8_t *data, size_t size, unsigned kind, size_t max_decoded, vmax_object *out);
const char *vmax_object_read_owned_max(uint8_t *data, size_t size, unsigned kind, size_t max_decoded,
                                       vmax_object *out);
void vmax_object_free(vmax_object *object);
/* Visit the object's voxels sorted by x, y, z, layer, colour (interop/vectors/README.md).
 * A nonzero return from each stops the walk with an error. */
const char *vmax_object_voxels(const vmax_object *object, int (*each)(void *context, const vmax_voxel *voxel),
                               void *context);
/* The object summary of interop/vectors/README.md: *text is NUL-terminated; free() it. */
const char *vmax_object_summary(const vmax_object *object, char **text, size_t *size);

enum vmax_palette_source {
    VMAX_PALETTE_DEFAULT, VMAX_PALETTE_SETTINGS, VMAX_PALETTE_SETTINGS_PNG, VMAX_PALETTE_PNG, VMAX_PALETTE_PICTURE
};
typedef struct {
    int source;                    /* vmax_palette_source */
    size_t color_count;
    uint8_t colors[255 * 4];       /* RGBA */
    const vmax_value *settings;    /* the settings dictionary when it counts, else NULL; the dictionaries
                                      in its "materials" array apply for sources settings and settings+png */
} vmax_palette;

enum vmax_contents_state { VMAX_CONTENTS_VOXELS, VMAX_CONTENTS_MESH, VMAX_CONTENTS_MISSING, VMAX_CONTENTS_ERROR };
typedef struct {
    const vmax_value *json;        /* the object's dictionary in scene.json, every key as written */
    const vmax_value *id;          /* its "id" string, or in version 2 the ID string before it */
    int contents_state;            /* vmax_contents_state */
    const char *contents_error;
    vmax_object contents;          /* objects naming one file share its decode; owner is NULL in all but the first */
    vmax_palette palette;
} vmax_scene_object;
typedef struct {
    const vmax_value *json;        /* scene.json */
    int64_t version;
    size_t object_count, group_count;
    vmax_scene_object *objects;
    const vmax_value *groups;      /* group_count dictionaries, each with an "id" string */
    const vmax_value *animation;   /* the animations.vmaxa object; NULL when the file is absent or invalid */
    int animation_error;           /* animations.vmaxa cannot be read, or is not UTF-8 JSON with an object at its root */
    void *owner;
} vmax_scene;

/* A .vmax directory, a .vmax.zip, or a single-file ZIP .vmax. */
const char *vmax_scene_open(const char *path, vmax_scene *out);
const char *vmax_scene_read_zip(const uint8_t *data, size_t size, vmax_scene *out);
/* Like vmax_scene_open and vmax_scene_read_zip, with max_decoded bytes in place of the 1 GiB bound on the package
 * files read, the bytes inflated from object data files and the memory the scene decodes into. The app can write
 * scenes past 1 GiB (about 31 solid 256³ objects); raise it to read them. Each object file stays limited to 1 GiB. */
const char *vmax_scene_open_max(const char *path, size_t max_decoded, vmax_scene *out);
const char *vmax_scene_read_zip_max(const uint8_t *data, size_t size, size_t max_decoded, vmax_scene *out);
void vmax_scene_free(vmax_scene *scene);
/* The scene summary of the reader contract: *text is NUL-terminated; free() it. */
const char *vmax_scene_summary(const vmax_scene *scene, char **text, size_t *size);

/* Whole-file read; 1 when the file cannot be opened or is not a regular file, -1 on a read or memory error. */
int vmax_read_file(const char *path, uint8_t **data, size_t *size);
/* Whole-file write to a new file, through a temporary file beside it that is renamed at the end; 1 when it exists or
 * cannot be created, -1 on a write or memory error. A failure leaves neither file. */
int vmax_write_file(const char *path, const uint8_t *data, size_t size);

/* Writer (docs/writing.md), byte for byte as the other writers in this repository. output is VMAX_COMPACT_FILE,
 * VMAX_ORIGINAL_FILE or VMAX_BINARY_PLIST. On success *out is from malloc (free() it); on failure it is NULL and
 * nothing is written. Snapshots are refused where the reader would refuse them. The original and plist encodings
 * also refuse a snapshot whose stats do not cover its voxels, one that holds voxels its stats count as none (for a
 * selection, count or selected count none), and a property list the reader would refuse, such as one whose shared
 * data passes 64 times its size plus 64 MiB. */
/* Object contents or a saved selection from the binary plist of its metadata dictionary and its snapshots. */
const char *vmax_write_contents(const uint8_t *metadata, size_t metadata_size, const vmax_snapshot *snapshots,
                                size_t count, unsigned output, uint8_t **out, size_t *size);
/* An active history from its snapshots. */
const char *vmax_write_history(const vmax_snapshot *snapshots, size_t count, unsigned output, uint8_t **out,
                               size_t *size);
/* An object file in any encoding converted to output. Compact input to compact returns the input bytes. */
const char *vmax_convert_object(unsigned kind, unsigned output, const uint8_t *data, size_t size, uint8_t **out,
                                size_t *out_size);
/* A scene directory converted to VMAX_COMPACT_FILE (scene.json v 6) or VMAX_ORIGINAL_FILE (v 6 becomes 5) in the new
 * directory out_dir, as docs/compatibility.md describes; a failure leaves no out_dir. POSIX systems only. */
const char *vmax_convert_scene(unsigned output, const char *in_dir, const char *out_dir);
#ifdef __cplusplus
}
#endif
#endif

#ifdef VMAX_IMPLEMENTATION
#ifndef VOXELMAX_VMAX_IMPLEMENTATION
#define VOXELMAX_VMAX_IMPLEMENTATION
#include <errno.h>
#include <float.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#if defined(__unix__) || defined(__APPLE__)
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#define VMAX_POSIX 1
#endif

/* Cap on output whose size the input does not fix in advance: inflated
 * metadata and original files, voxel expansion, archive entries. */
#ifndef VMAX_BUDGET
#define VMAX_BUDGET ((size_t)VMAX_LIMIT)
#endif
#define VMAX_MAX_DEPTH 100

typedef union vmax_block {
    struct { union vmax_block *next; size_t used, size; } h;
    double align_d;
    uint64_t align_u;
    void *align_p;
} vmax_block;
typedef struct vmax_owned { struct vmax_owned *next; void *p; } vmax_owned;
typedef struct { vmax_block *head; vmax_owned *owned; } vmax_arena;

static void *vmax_alloc(vmax_arena *a, size_t n) {
    vmax_block *b = a->head;
    size_t need;
    if (n > (size_t)-1 / 2) return NULL;
    need = (n + 7) & ~(size_t)7;
    if (!need) need = 8;
    if (!b || b->h.size - b->h.used < need) {
        size_t size = need > 65536 ? need : 65536;
        b = (vmax_block *)calloc(1, sizeof(vmax_block) + size);
        if (!b) return NULL;
        b->h.size = size;
        if (a->head && need > 4096) {
            b->h.next = a->head->h.next;
            a->head->h.next = b;
        } else {
            b->h.next = a->head;
            a->head = b;
        }
    }
    b->h.used += need;
    return (unsigned char *)(b + 1) + b->h.used - need;
}

static void *vmax_alloc_array(vmax_arena *a, size_t count, size_t size) {
    if (size && count > ((size_t)-1 / 2) / size) return NULL;
    return vmax_alloc(a, count * size);
}

static int vmax_adopt(vmax_arena *a, void *p) {
    vmax_owned *o = (vmax_owned *)vmax_alloc(a, sizeof *o);
    if (!o) { free(p); return 0; }
    o->p = p;
    o->next = a->owned;
    a->owned = o;
    return 1;
}

static void vmax_arena_free(vmax_arena *a) {
    vmax_owned *o;
    vmax_block *b = a->head;
    for (o = a->owned; o; o = o->next) free(o->p);
    while (b) {
        vmax_block *next = b->h.next;
        free(b);
        b = next;
    }
    a->head = NULL;
    a->owned = NULL;
}

static void vmax_arena_reset(vmax_arena *a) {
    vmax_owned *o;
    vmax_block *b;
    for (o = a->owned; o; o = o->next) free(o->p);
    a->owned = NULL;
    if (!a->head) return;
    for (b = a->head->h.next; b;) {
        vmax_block *next = b->h.next;
        free(b);
        b = next;
    }
    a->head->h.next = NULL;
    memset(a->head + 1, 0, a->head->h.used);
    a->head->h.used = 0;
}

static vmax_arena *vmax_arena_new(void) { return (vmax_arena *)calloc(1, sizeof(vmax_arena)); }

void vmax_owner_free(void *owner) {
    if (!owner) return;
    vmax_arena_free((vmax_arena *)owner);
    free(owner);
}

typedef struct { uint8_t *p; size_t n, cap; } vmax_buf;

static int vmax_reserve(vmax_buf *b, size_t extra) {
    size_t cap;
    uint8_t *p;
    if (b->p && extra <= b->cap - b->n) return 1;
    if (extra > (size_t)-1 / 2 - b->n) return 0;
    cap = b->cap ? b->cap : 256;
    while (cap - b->n < extra) cap *= 2;
    p = (uint8_t *)realloc(b->p, cap);
    if (!p) return 0;
    b->p = p;
    b->cap = cap;
    return 1;
}

static int vmax_put(vmax_buf *b, const void *p, size_t n) {
    if (!vmax_reserve(b, n)) return 0;
    if (n) memcpy(b->p + b->n, p, n);
    b->n += n;
    return 1;
}

static int vmax_putc(vmax_buf *b, int c) {
    uint8_t byte = (uint8_t)c;
    return vmax_put(b, &byte, 1);
}

static int vmax_printf(vmax_buf *b, const char *format, ...) {
    va_list args;
    int n;
    va_start(args, format);
    n = vsnprintf(NULL, 0, format, args);
    va_end(args);
    if (n < 0 || !vmax_reserve(b, (size_t)n + 1)) return 0;
    va_start(args, format);
    vsnprintf((char *)b->p + b->n, (size_t)n + 1, format, args);
    va_end(args);
    b->n += (size_t)n;
    return 1;
}

static uint32_t vmax_le16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t vmax_le32(const uint8_t *p) { return vmax_le16(p) | vmax_le16(p + 2) << 16; }
static uint64_t vmax_le64(const uint8_t *p) { return (uint64_t)vmax_le32(p) | (uint64_t)vmax_le32(p + 4) << 32; }
static uint64_t vmax_be(const uint8_t *p, unsigned n) {
    uint64_t v = 0;
    while (n--) v = v << 8 | *p++;
    return v;
}

static uint32_t vmax_crc32(const uint8_t *p, size_t n, uint32_t crc) {
    crc = ~crc;
    while (n--) {
        unsigned i;
        crc ^= *p++;
        for (i = 0; i < 8; ++i) crc = (crc >> 1) ^ ((0u - (crc & 1u)) & UINT32_C(0xedb88320));
    }
    return ~crc;
}

typedef struct { uint32_t h[8]; uint64_t length; uint8_t block[64]; size_t used; } vmax_sha256;

static uint32_t vmax_ror(uint32_t x, unsigned n) { return (x >> n) | (x << (32 - n)); }

static void vmax_sha256_block(vmax_sha256 *s, const uint8_t *p) {
    static const uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t w[64], a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4], f = s->h[5], g = s->h[6],
                    h = s->h[7];
    unsigned i;
    for (i = 0; i < 16; ++i)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (i = 16; i < 64; ++i) {
        uint32_t s0 = vmax_ror(w[i - 15], 7) ^ vmax_ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = vmax_ror(w[i - 2], 17) ^ vmax_ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    for (i = 0; i < 64; ++i) {
        uint32_t t1 = h + (vmax_ror(e, 6) ^ vmax_ror(e, 11) ^ vmax_ror(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
        uint32_t t2 = (vmax_ror(a, 2) ^ vmax_ror(a, 13) ^ vmax_ror(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    s->h[0] += a;
    s->h[1] += b;
    s->h[2] += c;
    s->h[3] += d;
    s->h[4] += e;
    s->h[5] += f;
    s->h[6] += g;
    s->h[7] += h;
}

static void vmax_sha256_init(vmax_sha256 *s) {
    static const uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                  0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memcpy(s->h, h, sizeof h);
    s->length = 0;
    s->used = 0;
}

static void vmax_sha256_add(vmax_sha256 *s, const void *data, size_t n) {
    const uint8_t *p = (const uint8_t *)data;
    s->length += n;
    while (n) {
        size_t take = 64 - s->used < n ? 64 - s->used : n;
        memcpy(s->block + s->used, p, take);
        s->used += take;
        p += take;
        n -= take;
        if (s->used == 64) {
            vmax_sha256_block(s, s->block);
            s->used = 0;
        }
    }
}

static void vmax_sha256_hex(vmax_sha256 *s, char out[65]) {
    uint64_t bits = s->length * 8;
    uint8_t pad = 0x80, length[8];
    unsigned i;
    vmax_sha256_add(s, &pad, 1);
    pad = 0;
    while (s->used != 56) vmax_sha256_add(s, &pad, 1);
    for (i = 0; i < 8; ++i) length[i] = (uint8_t)(bits >> (56 - 8 * i));
    vmax_sha256_add(s, length, 8);
    for (i = 0; i < 32; ++i) snprintf(out + 2 * i, 3, "%02x", (unsigned)(s->h[i / 4] >> (24 - 8 * (i % 4))) & 255u);
}

static void vmax_sha256_of(const void *data, size_t n, char out[65]) {
    vmax_sha256 s;
    vmax_sha256_init(&s);
    vmax_sha256_add(&s, data, n);
    vmax_sha256_hex(&s, out);
}

/* Plain LZ4 block (Apple COMPRESSION_LZ4_RAW) into exactly size bytes. */
/* M bytes from D back, as a byte-by-byte copy makes them: each pass doubles the repeating span. */
static void vmax_match(uint8_t *p, size_t D, size_t M) {
    if (D == 1) {
        memset(p, p[-1], M);
        return;
    }
    for (; M > D; p += D, M -= D, D += D) memcpy(p, p - D, D);
    memcpy(p, p - D, M);
}

static const char *vmax_lz4(const uint8_t *in, size_t n, uint8_t *out, size_t size) {
    size_t i = 0, o = 0;
    while (i < n) {
        unsigned token = in[i++];
        size_t literal = token >> 4, match, offset, k;
        if (literal == 15) {
            unsigned byte;
            do {
                if (i == n || literal > size) return "truncated LZ4 literal length";
                byte = in[i++];
                literal += byte;
            } while (byte == 255);
        }
        if (literal > n - i || literal > size - o) return "LZ4 literal beyond its block";
        memcpy(out + o, in + i, literal);
        i += literal;
        o += literal;
        if (i == n) break;
        if (n - i < 2) return "truncated LZ4 match";
        offset = vmax_le16(in + i);
        i += 2;
        if (!offset || offset > o) return "LZ4 match offset outside the output";
        match = (token & 15) + 4;
        if ((token & 15) == 15) {
            unsigned byte;
            do {
                if (i == n || match > size) return "truncated LZ4 match length";
                byte = in[i++];
                match += byte;
            } while (byte == 255);
        }
        if (match > size - o) return "LZ4 match beyond the declared size";
        if (match < 16)
            for (k = 0; k < match; ++k, ++o) out[o] = out[o - offset];
        else {
            vmax_match(out + o, offset, match);
            o += match;
        }
    }
    return o == size ? NULL : "LZ4 block shorter than the declared size";
}

/* LZFSE and LZVN decoding, ported from the reference implementation
 * (github.com/lzfse/lzfse: lzfse_decode_base.c, lzfse_fse.c, lzfse_fse.h,
 * lzfse_internal.h, lzvn_decode_base.c). Changes from the original: one-shot
 * decoding into a bounded, growing buffer; offsets instead of pointers; every
 * read and write checked; each block must produce exactly its declared size.
 *
 * Copyright (c) 2015-2016, Apple Inc. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without modification,
 * are permitted provided that the following conditions are met:
 *
 * 1.  Redistributions of source code must retain the above copyright notice,
 *     this list of conditions and the following disclaimer.
 *
 * 2.  Redistributions in binary form must reproduce the above copyright notice,
 *     this list of conditions and the following disclaimer in the documentation
 *     and/or other materials provided with the distribution.
 *
 * 3.  Neither the name of the copyright holder(s) nor the names of any contributors
 *     may be used to endorse or promote products derived from this software without
 *     specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT
 * SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED
 * TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR
 * BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING
 * IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY
 * OF SUCH DAMAGE.
 */

#define VMAX_LZFSE_L_SYMBOLS 20
#define VMAX_LZFSE_M_SYMBOLS 20
#define VMAX_LZFSE_D_SYMBOLS 64
#define VMAX_LZFSE_LITERAL_SYMBOLS 256
#define VMAX_LZFSE_L_STATES 64
#define VMAX_LZFSE_M_STATES 64
#define VMAX_LZFSE_D_STATES 256
#define VMAX_LZFSE_LITERAL_STATES 1024
#define VMAX_LZFSE_MATCHES_PER_BLOCK 10000
#define VMAX_LZFSE_LITERALS_PER_BLOCK (4 * VMAX_LZFSE_MATCHES_PER_BLOCK)
#define VMAX_LZFSE_MAX_M_VALUE 2359

typedef struct { int8_t k; uint8_t symbol; int16_t delta; } vmax_fse_entry;
typedef struct { uint8_t total_bits, value_bits; int16_t delta; int32_t vbase; } vmax_fse_value_entry;
typedef struct { uint64_t accum; int bits; } vmax_fse_in;

typedef struct {
    uint16_t l_freq[VMAX_LZFSE_L_SYMBOLS], m_freq[VMAX_LZFSE_M_SYMBOLS], d_freq[VMAX_LZFSE_D_SYMBOLS];
    uint16_t literal_freq[VMAX_LZFSE_LITERAL_SYMBOLS];
    vmax_fse_value_entry l_table[VMAX_LZFSE_L_STATES], m_table[VMAX_LZFSE_M_STATES], d_table[VMAX_LZFSE_D_STATES];
    vmax_fse_entry literal_table[VMAX_LZFSE_LITERAL_STATES];
    uint8_t literals[VMAX_LZFSE_LITERALS_PER_BLOCK + 64];
} vmax_lzfse_state;

static const uint8_t vmax_l_extra_bits[VMAX_LZFSE_L_SYMBOLS] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                                                0, 0, 0, 0, 0, 0, 2, 3, 5, 8};
static const int32_t vmax_l_base_value[VMAX_LZFSE_L_SYMBOLS] = {0,  1,  2,  3,  4,  5,  6,  7,  8,  9,
                                                                10, 11, 12, 13, 14, 15, 16, 20, 28, 60};
static const uint8_t vmax_m_extra_bits[VMAX_LZFSE_M_SYMBOLS] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                                                0, 0, 0, 0, 0, 0, 3, 5, 8, 11};
static const int32_t vmax_m_base_value[VMAX_LZFSE_M_SYMBOLS] = {0,  1,  2,  3,  4,  5,  6,  7,  8,  9,
                                                                10, 11, 12, 13, 14, 15, 16, 24, 56, 312};
static const uint8_t vmax_d_extra_bits[VMAX_LZFSE_D_SYMBOLS] = {
    0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 6, 6, 6, 6, 7, 7, 7, 7,
    8, 8, 8, 8, 9, 9, 9, 9, 10, 10, 10, 10, 11, 11, 11, 11, 12, 12, 12, 12, 13, 13, 13, 13, 14, 14, 14, 14, 15, 15, 15, 15};
static const int32_t vmax_d_base_value[VMAX_LZFSE_D_SYMBOLS] = {
    0,     1,     2,     3,     4,     6,     8,      10,     12,     16,     20,    24,    28,    36,    44,    52,
    60,    76,    92,    108,   124,   156,   188,    220,    252,    316,    380,   444,   508,   636,   764,   892,
    1020,  1276,  1532,  1788,  2044,  2556,  3068,   3580,   4092,   5116,   6140,  7164,  8188,  10236, 12284, 14332,
    16380, 20476, 24572, 28668, 32764, 40956, 49148,  57340,  65532,  81916,  98300, 114684, 131068, 163836, 196604, 229372};

static int vmax_clz32(uint32_t v) {
    int n = 0;
    while (!(v & UINT32_C(0x80000000))) {
        v <<= 1;
        ++n;
    }
    return n;
}

static int vmax_freq_ok(const uint16_t *freq, int symbols, int states) {
    int i, sum = 0;
    for (i = 0; i < symbols; ++i) sum += freq[i];
    return sum <= states;
}

/* Tables leave unused states zero; every reachable state stays below the state count. */
static void vmax_fse_table(int states, int symbols, const uint16_t *freq, vmax_fse_entry *t) {
    int n_clz = vmax_clz32((uint32_t)states), i, at = 0;
    memset(t, 0, sizeof *t * (size_t)states);
    for (i = 0; i < symbols; ++i) {
        int f = freq[i], k, j0, j;
        if (!f) continue;
        k = vmax_clz32((uint32_t)f) - n_clz;
        j0 = ((2 * states) >> k) - f;
        for (j = 0; j < f; ++j, ++at) {
            t[at].symbol = (uint8_t)i;
            if (j < j0) {
                t[at].k = (int8_t)k;
                t[at].delta = (int16_t)(((f + j) << k) - states);
            } else {
                t[at].k = (int8_t)(k - 1);
                t[at].delta = (int16_t)((j - j0) << (k - 1));
            }
        }
    }
}

static void vmax_fse_value_table(int states, int symbols, const uint16_t *freq, const uint8_t *vbits,
                                 const int32_t *vbase, vmax_fse_value_entry *t) {
    int n_clz = vmax_clz32((uint32_t)states), i, at = 0;
    memset(t, 0, sizeof *t * (size_t)states);
    for (i = 0; i < symbols; ++i) {
        int f = freq[i], k, j0, j;
        if (!f) continue;
        k = vmax_clz32((uint32_t)f) - n_clz;
        j0 = ((2 * states) >> k) - f;
        for (j = 0; j < f; ++j, ++at) {
            t[at].value_bits = vbits[i];
            t[at].vbase = vbase[i];
            if (j < j0) {
                t[at].total_bits = (uint8_t)(k + vbits[i]);
                t[at].delta = (int16_t)(((f + j) << k) - states);
            } else {
                t[at].total_bits = (uint8_t)(k - 1 + vbits[i]);
                t[at].delta = (int16_t)((j - j0) << (k - 1));
            }
        }
    }
}

/* Bit streams are read backwards from *pos down to lower. */
static int vmax_fse_init(vmax_fse_in *s, int n, const uint8_t *base, size_t *pos, size_t lower) {
    if (n < -8 || n > 0) return 0;
    if (n) {
        if (*pos < lower || *pos - lower < 8) return 0;
        *pos -= 8;
        s->accum = vmax_le64(base + *pos);
        s->bits = n + 64;
    } else {
        if (*pos < lower || *pos - lower < 7) return 0;
        size_t i;
        *pos -= 7;
        s->accum = 0;
        for (i = 7; i-- > 0;) s->accum = s->accum << 8 | base[*pos + i];
        s->bits = 56;
    }
    return !(s->accum >> s->bits);
}

static int vmax_fse_flush(vmax_fse_in *s, const uint8_t *base, size_t *pos, size_t lower) {
    int nbits = (63 - s->bits) & -8;
    size_t nbytes = (size_t)nbits >> 3;
    if (*pos < lower || *pos - lower < nbytes) return 0;
    *pos -= nbytes;
    /* The eight bytes stay inside the stream: vmax_fse_init consumed at least seven above *pos. */
    if (nbits) s->accum = s->accum << nbits | (vmax_le64(base + *pos) & ((UINT64_C(1) << nbits) - 1));
    s->bits += nbits;
    return 1;
}

static uint64_t vmax_fse_pull(vmax_fse_in *s, int n) {
    uint64_t result;
    if (n > s->bits) {
        s->bits = -1;
        return 0;
    }
    s->bits -= n;
    result = s->accum >> s->bits;
    s->accum &= (UINT64_C(1) << s->bits) - 1;
    return result;
}

static uint8_t vmax_fse_decode(uint16_t *state, const vmax_fse_entry *t, vmax_fse_in *in) {
    vmax_fse_entry e = t[*state];
    *state = (uint16_t)((uint16_t)e.delta + (uint16_t)vmax_fse_pull(in, e.k));
    return e.symbol;
}

static int32_t vmax_fse_value(uint16_t *state, const vmax_fse_value_entry *t, vmax_fse_in *in) {
    vmax_fse_value_entry e = t[*state];
    uint32_t bits = (uint32_t)vmax_fse_pull(in, e.total_bits);
    *state = (uint16_t)(e.delta + (int32_t)(bits >> e.value_bits));
    return e.vbase + (int32_t)(bits & ((UINT32_C(1) << e.value_bits) - 1));
}

static int vmax_lzfse_freq_value(uint32_t bits, int *nbits) {
    static const int8_t nbits_table[32] = {2, 3, 2, 5, 2, 3, 2, 8, 2, 3, 2, 5, 2, 3, 2, 14,
                                           2, 3, 2, 5, 2, 3, 2, 8, 2, 3, 2, 5, 2, 3, 2, 14};
    static const int8_t value_table[32] = {0, 2, 1, 4, 0, 3, 1, -1, 0, 2, 1, 5, 0, 3, 1, -1,
                                           0, 2, 1, 6, 0, 3, 1, -1, 0, 2, 1, 7, 0, 3, 1, -1};
    uint32_t b = bits & 31;
    int n = nbits_table[b];
    *nbits = n;
    if (n == 8) return 8 + (int)((bits >> 4) & 0xf);
    if (n == 14) return 24 + (int)((bits >> 4) & 0x3ff);
    return value_table[b];
}

typedef struct {
    uint32_t n_raw, n_literals, n_matches, n_literal_payload, n_lmd_payload;
    int literal_bits, lmd_bits;
    uint16_t literal_state[4], l_state, m_state, d_state;
    size_t header_size;
} vmax_lzfse_header;

static uint32_t vmax_field(uint64_t v, int offset, int nbits) {
    return (uint32_t)((v >> offset) & ((UINT64_C(1) << nbits) - 1));
}

static const char *vmax_lzfse_v2_header(const uint8_t *p, size_t avail, vmax_lzfse_header *h, vmax_lzfse_state *s) {
    uint64_t v0, v1, v2;
    size_t at = 32, end;
    uint32_t accum = 0;
    int accum_bits = 0, i;
    uint16_t *dst[4];
    int counts[4] = {VMAX_LZFSE_L_SYMBOLS, VMAX_LZFSE_M_SYMBOLS, VMAX_LZFSE_D_SYMBOLS, VMAX_LZFSE_LITERAL_SYMBOLS};
    if (avail < 32) return "truncated LZFSE block header";
    v0 = vmax_le64(p + 8);
    v1 = vmax_le64(p + 16);
    v2 = vmax_le64(p + 24);
    h->n_raw = vmax_le32(p + 4);
    h->n_literals = vmax_field(v0, 0, 20);
    h->n_literal_payload = vmax_field(v0, 20, 20);
    h->n_matches = vmax_field(v0, 40, 20);
    h->literal_bits = (int)vmax_field(v0, 60, 3) - 7;
    for (i = 0; i < 4; ++i) h->literal_state[i] = (uint16_t)vmax_field(v1, 10 * i, 10);
    h->n_lmd_payload = vmax_field(v1, 40, 20);
    h->lmd_bits = (int)vmax_field(v1, 60, 3) - 7;
    h->header_size = vmax_field(v2, 0, 32);
    h->l_state = (uint16_t)vmax_field(v2, 32, 10);
    h->m_state = (uint16_t)vmax_field(v2, 42, 10);
    h->d_state = (uint16_t)vmax_field(v2, 52, 10);
    end = h->header_size;
    if (end > avail) return "truncated LZFSE block header";
    memset(s->l_freq, 0, sizeof s->l_freq);
    memset(s->m_freq, 0, sizeof s->m_freq);
    memset(s->d_freq, 0, sizeof s->d_freq);
    memset(s->literal_freq, 0, sizeof s->literal_freq);
    if (end == 32) return NULL;
    if (end < 32) return "invalid LZFSE header size";
    dst[0] = s->l_freq;
    dst[1] = s->m_freq;
    dst[2] = s->d_freq;
    dst[3] = s->literal_freq;
    for (i = 0; i < 4; ++i) {
        int j;
        for (j = 0; j < counts[i]; ++j) {
            int nbits = 0;
            while (at < end && accum_bits + 8 <= 32) {
                accum |= (uint32_t)p[at++] << accum_bits;
                accum_bits += 8;
            }
            dst[i][j] = (uint16_t)vmax_lzfse_freq_value(accum, &nbits);
            if (nbits > accum_bits) return "invalid LZFSE frequency table";
            accum >>= nbits;
            accum_bits -= nbits;
        }
    }
    if (accum_bits >= 8 || at != end) return "invalid LZFSE frequency table";
    return NULL;
}

static const char *vmax_lzfse_v1_header(const uint8_t *p, size_t avail, vmax_lzfse_header *h, vmax_lzfse_state *s) {
    int i;
    if (avail < 772) return "truncated LZFSE block header";
    h->n_raw = vmax_le32(p + 4);
    h->n_literals = vmax_le32(p + 12);
    h->n_matches = vmax_le32(p + 16);
    h->n_literal_payload = vmax_le32(p + 20);
    h->n_lmd_payload = vmax_le32(p + 24);
    h->literal_bits = (int32_t)vmax_le32(p + 28);
    for (i = 0; i < 4; ++i) h->literal_state[i] = (uint16_t)vmax_le16(p + 32 + 2 * i);
    h->lmd_bits = (int32_t)vmax_le32(p + 40);
    h->l_state = (uint16_t)vmax_le16(p + 44);
    h->m_state = (uint16_t)vmax_le16(p + 46);
    h->d_state = (uint16_t)vmax_le16(p + 48);
    for (i = 0; i < VMAX_LZFSE_L_SYMBOLS; ++i) s->l_freq[i] = (uint16_t)vmax_le16(p + 50 + 2 * i);
    for (i = 0; i < VMAX_LZFSE_M_SYMBOLS; ++i) s->m_freq[i] = (uint16_t)vmax_le16(p + 90 + 2 * i);
    for (i = 0; i < VMAX_LZFSE_D_SYMBOLS; ++i) s->d_freq[i] = (uint16_t)vmax_le16(p + 130 + 2 * i);
    for (i = 0; i < VMAX_LZFSE_LITERAL_SYMBOLS; ++i) s->literal_freq[i] = (uint16_t)vmax_le16(p + 258 + 2 * i);
    h->header_size = 772;
    return NULL;
}

static const char *vmax_lzfse_block(const uint8_t *src, size_t n, size_t at, vmax_lzfse_header *h,
                                    vmax_lzfse_state *s, vmax_buf *out) {
    size_t lit_end, lit_pos, lmd_start, lmd_pos, used = 0, start = out->n, i;
    vmax_fse_in in;
    uint16_t state[4], l_state, m_state, d_state;
    int32_t D = -1;
    if (h->n_literals > VMAX_LZFSE_LITERALS_PER_BLOCK || h->n_matches > VMAX_LZFSE_MATCHES_PER_BLOCK ||
        h->literal_state[0] >= VMAX_LZFSE_LITERAL_STATES || h->literal_state[1] >= VMAX_LZFSE_LITERAL_STATES ||
        h->literal_state[2] >= VMAX_LZFSE_LITERAL_STATES || h->literal_state[3] >= VMAX_LZFSE_LITERAL_STATES ||
        h->l_state >= VMAX_LZFSE_L_STATES || h->m_state >= VMAX_LZFSE_M_STATES || h->d_state >= VMAX_LZFSE_D_STATES ||
        !vmax_freq_ok(s->l_freq, VMAX_LZFSE_L_SYMBOLS, VMAX_LZFSE_L_STATES) ||
        !vmax_freq_ok(s->m_freq, VMAX_LZFSE_M_SYMBOLS, VMAX_LZFSE_M_STATES) ||
        !vmax_freq_ok(s->d_freq, VMAX_LZFSE_D_SYMBOLS, VMAX_LZFSE_D_STATES) ||
        !vmax_freq_ok(s->literal_freq, VMAX_LZFSE_LITERAL_SYMBOLS, VMAX_LZFSE_LITERAL_STATES))
        return "invalid LZFSE block header";
    if ((uint64_t)h->n_raw > (uint64_t)h->n_literals + (uint64_t)h->n_matches * VMAX_LZFSE_MAX_M_VALUE)
        return "LZFSE block larger than its matches allow";
    lit_end = at + h->header_size + h->n_literal_payload;
    lmd_start = lit_end;
    if (h->header_size > n - at || h->n_literal_payload > n - at - h->header_size ||
        h->n_lmd_payload > n - lit_end)
        return "truncated LZFSE block";
    vmax_fse_table(VMAX_LZFSE_LITERAL_STATES, VMAX_LZFSE_LITERAL_SYMBOLS, s->literal_freq, s->literal_table);
    vmax_fse_value_table(VMAX_LZFSE_L_STATES, VMAX_LZFSE_L_SYMBOLS, s->l_freq, vmax_l_extra_bits, vmax_l_base_value, s->l_table);
    vmax_fse_value_table(VMAX_LZFSE_M_STATES, VMAX_LZFSE_M_SYMBOLS, s->m_freq, vmax_m_extra_bits, vmax_m_base_value, s->m_table);
    vmax_fse_value_table(VMAX_LZFSE_D_STATES, VMAX_LZFSE_D_SYMBOLS, s->d_freq, vmax_d_extra_bits, vmax_d_base_value, s->d_table);

    lit_pos = lit_end;
    if (!vmax_fse_init(&in, h->literal_bits, src, &lit_pos, 0)) return "invalid LZFSE literal stream";
    memcpy(state, h->literal_state, sizeof state);
    for (i = 0; i < h->n_literals; i += 4) {
        if (!vmax_fse_flush(&in, src, &lit_pos, 0)) return "invalid LZFSE literal stream";
        s->literals[i + 0] = vmax_fse_decode(&state[0], s->literal_table, &in);
        s->literals[i + 1] = vmax_fse_decode(&state[1], s->literal_table, &in);
        s->literals[i + 2] = vmax_fse_decode(&state[2], s->literal_table, &in);
        s->literals[i + 3] = vmax_fse_decode(&state[3], s->literal_table, &in);
        if (in.bits < 0) return "invalid LZFSE literal stream";
    }

    if (!vmax_reserve(out, (size_t)h->n_raw + 16)) return "out of memory";
    lmd_pos = lmd_start + h->n_lmd_payload;
    if (!vmax_fse_init(&in, h->lmd_bits, src, &lmd_pos, lmd_start)) return "invalid LZFSE match stream";
    l_state = h->l_state;
    m_state = h->m_state;
    d_state = h->d_state;
    for (i = 0; i < h->n_matches; ++i) {
        int32_t L, M, new_d;
        size_t produced;
        if (!vmax_fse_flush(&in, src, &lmd_pos, lmd_start)) return "invalid LZFSE match stream";
        L = vmax_fse_value(&l_state, s->l_table, &in);
        M = vmax_fse_value(&m_state, s->m_table, &in);
        new_d = vmax_fse_value(&d_state, s->d_table, &in);
        if (in.bits < 0) return "invalid LZFSE match stream";
        D = new_d ? new_d : D;
        if ((uint32_t)L > ((h->n_literals + 3) & ~3u) - used) return "LZFSE literal beyond the block";
        produced = out->n;
        if (D < 0 || (size_t)D > produced + (size_t)L) return "LZFSE match distance outside the output";
        if ((size_t)L + (size_t)M > (size_t)h->n_raw - (produced - start)) return "LZFSE block larger than declared";
        if (L <= 16 && M <= 16 && D >= 16) {
            memcpy(out->p + out->n, s->literals + used, 16);
            memcpy(out->p + out->n + L, out->p + out->n + L - D, 16);
            used += (size_t)L;
            out->n += (size_t)(L + M);
            continue;
        }
        memcpy(out->p + out->n, s->literals + used, (size_t)L);
        used += (size_t)L;
        out->n += (size_t)L;
        vmax_match(out->p + out->n, (size_t)D, (size_t)M);
        out->n += (size_t)M;
    }
    if (out->n - start != h->n_raw) return "LZFSE block shorter than declared";
    return NULL;
}

/* LZVN payload into exactly size bytes appended to out; matches may reach earlier output. */
static const char *vmax_lzvn(const uint8_t *src, size_t n, vmax_buf *out, size_t size) {
    size_t i = 0, end, D = 0;
    if (!vmax_reserve(out, size)) return "out of memory";
    end = out->n + size;
    for (;;) {
        unsigned op;
        size_t opc_len = 1, L = 0, M = 0;
        int literal_only = 0;
        if (i >= n) return "LZVN stream without end marker";
        op = src[i];
        if (op == 6) {
            if (n - i < 8) return "truncated LZVN end marker";
            if (i + 8 != n || out->n != end) return "LZVN block length mismatch";
            return NULL;
        }
        if (op == 14 || op == 22) {
            ++i;
            continue;
        }
        if ((op >= 0x70 && op < 0x80) || (op >= 0xd0 && op < 0xe0) || (op < 0x40 && (op & 7) == 6))
            return "invalid LZVN opcode";
        if (op >= 0xe0) {
            if (op == 0xe0 || op == 0xf0) {
                if (n - i < 2) return "truncated LZVN opcode";
                opc_len = 2;
            }
            if (op < 0xf0) {
                literal_only = 1;
                L = op == 0xe0 ? (size_t)src[i + 1] + 16 : (op & 15);
            } else {
                M = op == 0xf0 ? (size_t)src[i + 1] + 16 : (op & 15);
            }
        } else if (op >= 0xa0 && op < 0xc0) {
            uint32_t opc23;
            opc_len = 3;
            if (n - i < 3) return "truncated LZVN opcode";
            opc23 = vmax_le16(src + i + 1);
            L = (op >> 3) & 3;
            M = (((op & 7) << 2) | (opc23 & 3)) + 3;
            D = opc23 >> 2;
        } else {
            L = op >> 6;
            M = ((op >> 3) & 7) + 3;
            if ((op & 7) == 7) {
                opc_len = 3;
                if (n - i < 3) return "truncated LZVN opcode";
                D = vmax_le16(src + i + 1);
            } else if ((op & 7) != 6) {
                opc_len = 2;
                if (n - i < 2) return "truncated LZVN opcode";
                D = (size_t)(op & 7) << 8 | src[i + 1];
            }
        }
        if (L > n - i - opc_len) return "truncated LZVN literal";
        if (L > end - out->n) return "LZVN block larger than declared";
        memcpy(out->p + out->n, src + i + opc_len, L);
        out->n += L;
        i += opc_len + L;
        if (literal_only) continue;
        if (!D || D > out->n) return "LZVN match distance outside the output";
        if (M > end - out->n) return "LZVN block larger than declared";
        vmax_match(out->p + out->n, D, M);
        out->n += M;
    }
}

static const char vmax_over_limit[] = "LZFSE output exceeds its limit";

/* Decode an LZFSE stream to its end marker, which ends at *end. Output above limit is vmax_over_limit. */
static const char *vmax_lzfse_to(const uint8_t *src, size_t n, vmax_buf *out, size_t limit, size_t *end) {
    size_t at = 0;
    vmax_lzfse_state *s = NULL;
    const char *error = NULL;
    for (;;) {
        uint32_t magic;
        if (n - at < 4) { error = "truncated LZFSE stream"; break; }
        magic = vmax_le32(src + at);
        if (magic == UINT32_C(0x24787662)) {
            *end = at + 4;
            break;
        }
        if (magic == UINT32_C(0x2d787662)) {
            uint32_t raw;
            if (n - at < 8) { error = "truncated LZFSE block header"; break; }
            raw = vmax_le32(src + at + 4);
            if (raw > n - at - 8) { error = "truncated LZFSE raw block"; break; }
            if (raw > limit - out->n) { error = vmax_over_limit; break; }
            if (!vmax_put(out, src + at + 8, raw)) { error = "out of memory"; break; }
            at += 8 + (size_t)raw;
        } else if (magic == UINT32_C(0x6e787662)) {
            uint32_t raw, payload;
            if (n - at < 12) { error = "truncated LZFSE block header"; break; }
            raw = vmax_le32(src + at + 4);
            payload = vmax_le32(src + at + 8);
            if (payload > n - at - 12) { error = "truncated LZVN block"; break; }
            if (raw > limit - out->n) { error = vmax_over_limit; break; }
            if ((uint64_t)raw > (uint64_t)payload * 271) { error = "LZVN block larger than its payload allows"; break; }
            if ((error = vmax_lzvn(src + at + 12, payload, out, raw))) break;
            at += 12 + (size_t)payload;
        } else if (magic == UINT32_C(0x31787662) || magic == UINT32_C(0x32787662)) {
            vmax_lzfse_header h;
            if (!s && !(s = (vmax_lzfse_state *)malloc(sizeof *s))) { error = "out of memory"; break; }
            error = magic == UINT32_C(0x32787662) ? vmax_lzfse_v2_header(src + at, n - at, &h, s)
                                                  : vmax_lzfse_v1_header(src + at, n - at, &h, s);
            if (error) break;
            if (h.n_raw > limit - out->n) { error = vmax_over_limit; break; }
            if ((error = vmax_lzfse_block(src, n, at, &h, s, out))) break;
            at += h.header_size + h.n_literal_payload + h.n_lmd_payload;
        } else {
            error = "invalid LZFSE block";
            break;
        }
    }
    free(s);
    return error;
}

/* Values */

static const vmax_value *vmax_dict_find(const vmax_value *dict, const uint8_t *key, size_t n) {
    size_t i;
    if (!dict || dict->type != VMAX_DICT) return NULL;
    for (i = 0; i < dict->n; ++i) {
        const vmax_value *k = &dict->items[2 * i];
        if (k->type == VMAX_STRING && k->n == n && (!n || !memcmp(k->s, key, n))) return &dict->items[2 * i + 1];
    }
    return NULL;
}

const vmax_value *vmax_dict_get(const vmax_value *dict, const char *key) {
    size_t i, n = strlen(key);
    if (!dict || dict->type != VMAX_DICT) return NULL;
    for (i = 0; i < dict->n; ++i) {
        const vmax_value *k = &dict->items[2 * i];
        if (k->type == VMAX_STRING && k->n == n && !memcmp(k->s, key, n)) return &dict->items[2 * i + 1];
    }
    return NULL;
}

static int vmax_is(const vmax_value *v, int type) { return v && v->type == type; }

static int vmax_is_key(const vmax_value *v, const char *key) {
    size_t n = strlen(key);
    return v->type == VMAX_STRING && v->n == n && !memcmp(v->s, key, n);
}

static int vmax_in_int64(double d) { return d >= -9223372036854775808.0 && d < 9223372036854775808.0; }

/* NSNumber.intValue: integers keep their low 64 bits, reals truncate and saturate. */
static int vmax_int_value(const vmax_value *v, int64_t *out) {
    if (!v) return 0;
    if (v->type == VMAX_INT || v->type == VMAX_BOOL) {
        *out = (int64_t)v->u;
        return 1;
    }
    if (v->type != VMAX_REAL) return 0;
    if (v->d != v->d) *out = 0;
    else if (v->d >= 9223372036854775808.0) *out = INT64_MAX;
    else if (v->d < -9223372036854775808.0) *out = INT64_MIN;
    else *out = (int64_t)v->d;
    return 1;
}

/* Int(exactly: NSNumber), which compares the saturated intValue with the number.
 * Plist integers of 1, 2, 4 and 16 bytes are unsigned; a 16-byte integer is its low 64 bits. */
static int vmax_exact_int(const vmax_value *v, int64_t *out) {
    if (!v) return 0;
    if (v->type == VMAX_BOOL || (v->type == VMAX_INT && v->width != 8)) {
        if (v->u > (uint64_t)INT64_MAX) return 0;
        *out = (int64_t)v->u;
        return 1;
    }
    if (v->type == VMAX_INT) {
        *out = (int64_t)v->u;
        return 1;
    }
    if (v->type == VMAX_REAL && vmax_in_int64(v->d) && (double)(int64_t)v->d == v->d) {
        *out = (int64_t)v->d;
        return 1;
    }
    if (v->type == VMAX_REAL && v->d == 9223372036854775808.0) {
        *out = INT64_MAX;
        return 1;
    }
    return 0;
}

static int vmax_is_number(const vmax_value *v) {
    return v && (v->type == VMAX_INT || v->type == VMAX_REAL || v->type == VMAX_BOOL);
}

/* Swift `is Bool` on a property list number: a Boolean, or a number equal to 0 or 1. */
static int vmax_bool_value(const vmax_value *v, int *out) {
    if (!vmax_is_number(v)) return 0;
    if (v->type == VMAX_REAL) {
        if (v->d != 0 && v->d != 1) return 0;
        *out = v->d == 1;
        return 1;
    }
    if (v->u > 1) return 0;
    *out = (int)v->u;
    return 1;
}

static int vmax_real_value(const vmax_value *v, double *out) {
    if (!v) return 0;
    if (v->type == VMAX_REAL) *out = v->d;
    else if (v->type == VMAX_INT) *out = v->width == 8 ? (double)(int64_t)v->u : (double)v->u;
    else return 0;
    return 1;
}

typedef struct { const uint8_t *s; size_t n, index; } vmax_key_ref;

static int vmax_key_cmp(const void *a, const void *b) {
    const vmax_key_ref *x = (const vmax_key_ref *)a, *y = (const vmax_key_ref *)b;
    size_t n = x->n < y->n ? x->n : y->n;
    int c = n ? memcmp(x->s, y->s, n) : 0;
    if (c) return c;
    if (x->n != y->n) return x->n < y->n ? -1 : 1;
    return x->index < y->index ? -1 : x->index > y->index;
}

/* JSON keeps the last of a repeated key; a property list may not repeat one. */
static const char *vmax_dedupe_keys(vmax_value *dict, int keep_last) {
    vmax_key_ref *refs;
    uint8_t *drop;
    size_t i, kept = 0;
    if (dict->n < 2) return NULL;
    refs = (vmax_key_ref *)malloc(dict->n * sizeof *refs);
    drop = (uint8_t *)calloc(dict->n, 1);
    if (!refs || !drop) {
        free(refs);
        free(drop);
        return "out of memory";
    }
    for (i = 0; i < dict->n; ++i) {
        refs[i].s = dict->items[2 * i].s;
        refs[i].n = dict->items[2 * i].n;
        refs[i].index = i;
    }
    qsort(refs, dict->n, sizeof *refs, vmax_key_cmp);
    for (i = 1; i < dict->n; ++i) {
        if (refs[i].n != refs[i - 1].n || (refs[i].n && memcmp(refs[i].s, refs[i - 1].s, refs[i].n))) continue;
        if (!keep_last) {
            free(refs);
            free(drop);
            return "property list dictionary repeats a key";
        }
        drop[refs[i - 1].index] = 1;
    }
    for (i = 0; i < dict->n; ++i) {
        if (drop[i]) continue;
        dict->items[2 * kept] = dict->items[2 * i];
        dict->items[2 * kept + 1] = dict->items[2 * i + 1];
        ++kept;
    }
    dict->n = kept;
    free(refs);
    free(drop);
    return NULL;
}

/* Binary property lists (Apple bplist00) */

/* Every decoded object is kept by index. size counts the values of its expanded tree, bytes the stored bytes of its
 * strings and data, height its depth below it. */
typedef struct { const vmax_value *v; uint64_t size, bytes; int height; unsigned char state; } vmax_bplist_memo;

typedef struct {
    const uint8_t *p;
    size_t n;
    unsigned offset_size, ref_size;
    uint64_t count, table;
    vmax_bplist_memo *memo;
    vmax_arena *arena;
} vmax_bplist;

static size_t vmax_utf8_put(uint8_t *out, uint32_t c) {
    if (c < 0x80) { out[0] = (uint8_t)c; return 1; }
    if (c < 0x800) { out[0] = (uint8_t)(0xc0 | c >> 6); out[1] = (uint8_t)(0x80 | (c & 63)); return 2; }
    if (c < 0x10000) {
        out[0] = (uint8_t)(0xe0 | c >> 12);
        out[1] = (uint8_t)(0x80 | ((c >> 6) & 63));
        out[2] = (uint8_t)(0x80 | (c & 63));
        return 3;
    }
    out[0] = (uint8_t)(0xf0 | c >> 18);
    out[1] = (uint8_t)(0x80 | ((c >> 12) & 63));
    out[2] = (uint8_t)(0x80 | ((c >> 6) & 63));
    out[3] = (uint8_t)(0x80 | (c & 63));
    return 4;
}

static const char *vmax_bplist_count(vmax_bplist *b, size_t *at, unsigned lo, uint64_t *count) {
    unsigned marker, width;
    if (lo != 15) {
        *count = lo;
        return NULL;
    }
    if (*at >= b->table) return "truncated property list";
    marker = b->p[(*at)++];
    if ((marker >> 4) != 1 || (marker & 15) > 4) return "invalid property list length";
    width = 1u << (marker & 15);
    if (b->table - *at < width) return "truncated property list";
    *count = vmax_be(b->p + *at + (width == 16 ? 8 : 0), width == 16 ? 8 : width);
    *at += width;
    if (*count > (uint64_t)INT64_MAX) return "invalid property list length";
    return NULL;
}

static const char vmax_bplist_collection[] = "property list collection";

static const char *vmax_bplist_scalar(vmax_bplist *b, uint64_t ref, vmax_value *v);

static const char *vmax_bplist_object(vmax_bplist *b, uint64_t ref, vmax_value *v, int depth) {
    vmax_bplist_memo *m;
    const char *error = NULL;
    if (ref >= b->count) return "property list reference out of range";
    m = &b->memo[ref];
    if (m->state == 1) return "property list contains a cycle";
    if (depth + m->height > VMAX_MAX_DEPTH) return "property list nested too deeply";
    if (m->state == 2) {
        *v = *m->v;
        return NULL;
    }
    m->state = 1;
    error = vmax_bplist_scalar(b, ref, v);
    if (error == vmax_bplist_collection) {
        size_t at, i;
        uint64_t count, refs, size = 1, bytes = 0, byte_budget = 64 * (uint64_t)b->n + (UINT64_C(64) << 20);
        unsigned lo, hi;
        int height = -1;
        at = (size_t)vmax_be(b->p + b->table + ref * b->offset_size, b->offset_size);
        hi = b->p[at] >> 4;
        lo = b->p[at] & 15;
        ++at;
        error = vmax_bplist_count(b, &at, lo, &count);
        refs = hi == 13 ? 2 * count : count;
        if (!error && (count > (b->table - at) / b->ref_size || refs > (b->table - at) / b->ref_size))
            error = "truncated property list";
        if (!error) {
            v->type = hi == 10 ? VMAX_ARRAY : VMAX_DICT;
            v->n = (size_t)count;
            if (refs && !(v->items = (vmax_value *)vmax_alloc_array(b->arena, (size_t)refs, sizeof(vmax_value))))
                error = "out of memory";
        }
        for (i = 0; i < refs && !error; ++i) {
            uint64_t child = vmax_be(b->p + at + i * b->ref_size, b->ref_size);
            size_t slot = hi == 13 ? (i < count ? 2 * i : 2 * (i - (size_t)count) + 1) : i;
            error = vmax_bplist_object(b, child, &v->items[slot], depth + 1);
            if (!error && hi == 13 && i < count && v->items[slot].type != VMAX_STRING)
                error = "property list dictionary key is not a string";
            if (!error) {
                size += b->memo[child].size;
                bytes += b->memo[child].bytes;
                if (b->memo[child].height > height) height = b->memo[child].height;
                if (size > b->n) error = "property list expands to more values than it has bytes";
                else if (bytes > byte_budget) error = "property list strings and data expand past 64 times its size plus 64 MiB";
            }
        }
        if (!error && hi == 13) error = vmax_dedupe_keys(v, 0);
        m->size = size;
        m->bytes = bytes;
        m->height = height + 1;
    } else m->size = 1;
    if (error) return error;
    m->state = 2;
    m->v = v;
    return NULL;
}

/* Decodes every object but arrays and dictionaries, for which it returns vmax_bplist_collection. */
static const char *vmax_bplist_scalar(vmax_bplist *b, uint64_t ref, vmax_value *v) {
    size_t at, avail, i;
    uint64_t off, count;
    unsigned marker, hi, lo;
    const char *error = NULL;
    off = vmax_be(b->p + b->table + ref * b->offset_size, b->offset_size);
    if (off < 8 || off >= b->table) return "property list offset out of range";
    at = (size_t)off;
    marker = b->p[at++];
    hi = marker >> 4;
    lo = marker & 15;
    avail = (size_t)b->table - at;
    memset(v, 0, sizeof *v);
    switch (hi) {
    case 0:
        if (lo == 0) v->type = VMAX_NULL;
        else if (lo == 8 || lo == 9) {
            v->type = VMAX_BOOL;
            v->u = lo == 9;
        } else return "invalid property list object";
        return NULL;
    case 1:
        if (lo > 4) return "invalid property list integer";
        v->type = VMAX_INT;
        v->width = 1u << lo;
        if (avail < v->width) return "truncated property list";
        if (v->width == 16) {
            v->hi = vmax_be(b->p + at, 8);
            v->u = vmax_be(b->p + at + 8, 8);
        } else v->u = vmax_be(b->p + at, v->width);
        return NULL;
    case 2:
    case 3:
        if ((hi == 2 && lo != 2 && lo != 3) || (hi == 3 && lo != 3)) return "invalid property list number";
        v->type = hi == 3 ? VMAX_DATE : VMAX_REAL;
        v->width = 1u << lo;
        if (avail < v->width) return "truncated property list";
        if (v->width == 4) {
            uint32_t bits = (uint32_t)vmax_be(b->p + at, 4);
            float f;
            memcpy(&f, &bits, 4);
            v->d = f;
        } else {
            uint64_t bits = vmax_be(b->p + at, 8);
            memcpy(&v->d, &bits, 8);
        }
        return NULL;
    case 4:
    case 5:
    case 6:
    case 8:
        break;
    case 10:
    case 13:
        return vmax_bplist_collection;
    default:
        return "invalid property list object";
    }
    if (hi == 8) {
        if (lo > 7 || avail < lo + 1u) return "invalid property list UID";
        v->type = VMAX_UID;
        v->u = vmax_be(b->p + at, lo + 1);
        return NULL;
    }
    if ((error = vmax_bplist_count(b, &at, lo, &count))) return error;
    avail = (size_t)b->table - at;
    b->memo[ref].bytes = hi == 6 ? 2 * count : count;
    if (hi == 4) {
        if (count > avail) return "truncated property list";
        v->type = VMAX_DATA;
        v->s = b->p + at;
        v->n = (size_t)count;
        return NULL;
    }
    if (hi == 5) {
        if (count > avail) return "truncated property list";
        for (i = 0; i < count; ++i)
            if (b->p[at + i] >= 0x80) return "property list ASCII string holds a byte above 0x7F";
        v->type = VMAX_STRING;
        v->s = b->p + at;
        v->n = (size_t)count;
        return NULL;
    }
    if (hi == 6) {
        uint8_t *out;
        size_t used = 0;
        if (count > avail / 2) return "truncated property list";
        if (!(out = (uint8_t *)vmax_alloc_array(b->arena, (size_t)count, 3))) return "out of memory";
        for (i = 0; i < count; ++i) {
            uint32_t c = vmax_be(b->p + at + 2 * i, 2) & 0xffffu;
            if (c >= 0xd800 && c < 0xdc00 && i + 1 < count) {
                uint32_t d = vmax_be(b->p + at + 2 * i + 2, 2) & 0xffffu;
                if (d >= 0xdc00 && d < 0xe000) {
                    c = 0x10000 + ((c - 0xd800) << 10) + (d - 0xdc00);
                    ++i;
                }
            }
            if (c >= 0xd800 && c < 0xe000) c = 0xfffd;
            used += vmax_utf8_put(out + used, c);
        }
        v->type = VMAX_STRING;
        v->s = out;
        v->n = used;
        return NULL;
    }
    return "invalid property list object";
}

/* data must outlive the tree; nodes are allocated in arena. */
static const char *vmax_bplist_parse(const uint8_t *data, size_t n, vmax_arena *arena, vmax_value **root) {
    vmax_bplist b;
    const uint8_t *t;
    uint64_t top;
    const char *error;
    if (n < 8 + 1 + 32 || memcmp(data, "bplist00", 8)) return "not a binary property list";
    t = data + n - 32;
    memset(&b, 0, sizeof b);
    b.p = data;
    b.n = n;
    b.arena = arena;
    b.offset_size = t[6];
    b.ref_size = t[7];
    b.count = vmax_be(t + 8, 8);
    top = vmax_be(t + 16, 8);
    b.table = vmax_be(t + 24, 8);
    if (b.offset_size < 1 || b.offset_size > 8 || b.ref_size < 1 || b.ref_size > 8 || b.count < 1 ||
        top >= b.count || b.table < 9 || b.table >= n - 32 || b.count > (n - 32 - b.table) / b.offset_size ||
        b.table + b.count * b.offset_size != n - 32 ||
        (b.ref_size < 8 && (UINT64_C(1) << (8 * b.ref_size)) <= b.count) ||
        (b.offset_size < 8 && (UINT64_C(1) << (8 * b.offset_size)) <= b.table))
        return "invalid property list trailer";
    if (!(b.memo = (vmax_bplist_memo *)calloc((size_t)b.count, sizeof *b.memo))) return "out of memory";
    if (!(*root = (vmax_value *)vmax_alloc(arena, sizeof(vmax_value)))) error = "out of memory";
    else error = vmax_bplist_object(&b, top, *root, 0);
    free(b.memo);
    return error;
}

const char *vmax_plist_read(const uint8_t *data, size_t size, vmax_value **root, void **owner) {
    vmax_arena *a = vmax_arena_new();
    uint8_t *copy;
    const char *error;
    *owner = NULL;
    if (!a) return "out of memory";
    if (!(copy = (uint8_t *)vmax_alloc(a, size))) error = "out of memory";
    else {
        if (size) memcpy(copy, data, size);
        error = vmax_bplist_parse(copy, size, a, root);
    }
    if (error) vmax_owner_free(a);
    else *owner = a;
    return error;
}

/* The canonical metadata dump of interop/vectors/README.md. */
static const char *vmax_dump(const vmax_value *v, vmax_sha256 *h, int depth) {
    char text[40];
    size_t i;
    const char *error = NULL;
    if (depth > VMAX_MAX_DEPTH) return "property list nested too deeply";
    switch (v->type) {
    case VMAX_BOOL:
        vmax_sha256_add(h, v->u ? "T" : "F", 1);
        return NULL;
    case VMAX_INT:
        if (v->width == 8) snprintf(text, sizeof text, "i%lld", (long long)(int64_t)v->u);
        else snprintf(text, sizeof text, "i%llu", (unsigned long long)v->u);
        break;
    case VMAX_REAL:
    case VMAX_DATE:
        if (v->type == VMAX_REAL && v->width == 4) {
            float f = (float)v->d;
            uint32_t bits;
            memcpy(&bits, &f, 4);
            snprintf(text, sizeof text, "f%08lx", (unsigned long)bits);
        } else {
            uint64_t bits;
            memcpy(&bits, &v->d, 8);
            snprintf(text, sizeof text, "%c%08lx%08lx", v->type == VMAX_DATE ? 't' : 'r', (unsigned long)(bits >> 32),
                    (unsigned long)(bits & 0xffffffffu));
        }
        break;
    case VMAX_STRING:
    case VMAX_DATA:
        snprintf(text, sizeof text, "%c%llu:", v->type == VMAX_STRING ? 's' : 'd', (unsigned long long)v->n);
        vmax_sha256_add(h, text, strlen(text));
        vmax_sha256_add(h, v->s, v->n);
        return NULL;
    case VMAX_ARRAY:
        vmax_sha256_add(h, "[", 1);
        for (i = 0; i < v->n && !error; ++i) {
            error = vmax_dump(&v->items[i], h, depth + 1);
            vmax_sha256_add(h, ",", 1);
        }
        vmax_sha256_add(h, "]", 1);
        return error;
    case VMAX_DICT: {
        vmax_key_ref *refs = (vmax_key_ref *)malloc((v->n ? v->n : 1) * sizeof *refs);
        if (!refs) return "out of memory";
        for (i = 0; i < v->n; ++i) {
            refs[i].s = v->items[2 * i].s;
            refs[i].n = v->items[2 * i].n;
            refs[i].index = i;
        }
        qsort(refs, v->n, sizeof *refs, vmax_key_cmp);
        vmax_sha256_add(h, "{", 1);
        for (i = 0; i < v->n && !error; ++i) {
            error = vmax_dump(&v->items[2 * refs[i].index], h, depth + 1);
            vmax_sha256_add(h, "=", 1);
            if (!error) error = vmax_dump(&v->items[2 * refs[i].index + 1], h, depth + 1);
            vmax_sha256_add(h, ",", 1);
        }
        vmax_sha256_add(h, "}", 1);
        free(refs);
        return error;
    }
    default:
        return "unsupported property list value";
    }
    vmax_sha256_add(h, text, strlen(text));
    return NULL;
}

/* UTF-8 as Swift's String(data:encoding: .utf8) takes it: well-formed, no
 * surrogates, at most U+10FFFF; a leading byte order mark is dropped. */
static int vmax_utf8_valid(const uint8_t *s, size_t n) {
    size_t i = 0;
    while (i < n) {
        unsigned c = s[i], need, min;
        uint32_t v;
        if (c < 0x80) { ++i; continue; }
        if (c >= 0xc2 && c < 0xe0) { need = 1; min = 0x80; v = c & 31; }
        else if (c >= 0xe0 && c < 0xf0) { need = 2; min = 0x800; v = c & 15; }
        else if (c >= 0xf0 && c < 0xf5) { need = 3; min = 0x10000; v = c & 7; }
        else return 0;
        if (n - i - 1 < need) return 0;
        for (++i; need--; ++i) {
            if ((s[i] & 0xc0) != 0x80) return 0;
            v = v << 6 | (s[i] & 63u);
        }
        if (v < min || v > 0x10ffff || (v >= 0xd800 && v < 0xe000)) return 0;
    }
    return 1;
}

typedef struct { const uint8_t *p; size_t n, at; } vmax_reader;

static const char *vmax_cbor_argument(vmax_reader *r, unsigned info, uint64_t *arg, int *indefinite) {
    unsigned width;
    *indefinite = 0;
    if (info < 24) {
        *arg = info;
        return NULL;
    }
    if (info == 31) {
        *indefinite = 1;
        return NULL;
    }
    if (info > 27) return "reserved CBOR additional information";
    width = 1u << (info - 24);
    if (r->n - r->at < width) return "truncated CBOR";
    *arg = vmax_be(r->p + r->at, width);
    r->at += width;
    return NULL;
}

static int vmax_cbor_break(const vmax_reader *r) { return r->at < r->n && r->p[r->at] == 0xff; }

static double vmax_bits_double(uint64_t bits) {
    double d;
    memcpy(&d, &bits, 8);
    return d;
}

static double vmax_half(unsigned h) {
    double sign = (h & 0x8000) ? -1 : 1, mant = h & 0x3ff;
    unsigned exp = (h >> 10) & 31;
    if (exp == 0) return sign * mant / 16777216.0;
    if (exp == 31) return mant == 0 ? sign * vmax_bits_double(UINT64_C(0x7ff0000000000000))
                                    : vmax_bits_double(UINT64_C(0x7ff8000000000000));
    return sign * (1024 + mant) * vmax_bits_double((uint64_t)(exp - 25 + 1023) << 52);
}

/* Identity bytes: equal for CBOR values Swift's CBOR == calls equal. *nan is set
 * when the value holds a NaN, which equals nothing. Text compares by bytes. */
static int vmax_identity(const vmax_value *v, vmax_buf *out, int *nan, int depth);

typedef struct { size_t at, key, end; const uint8_t *base; } vmax_pair_ref;

static int vmax_pair_cmp(const void *a, const void *b) {
    const vmax_pair_ref *x = (const vmax_pair_ref *)a, *y = (const vmax_pair_ref *)b;
    size_t n = x->key < y->key ? x->key : y->key;
    int c = memcmp(x->base + x->at, y->base + y->at, n);
    if (c) return c;
    return x->key < y->key ? -1 : x->key > y->key;
}

static int vmax_identity_head(vmax_buf *out, unsigned type, uint64_t arg) {
    uint8_t b[9];
    unsigned i;
    b[0] = (uint8_t)type;
    for (i = 0; i < 8; ++i) b[1 + i] = (uint8_t)(arg >> (56 - 8 * i));
    return vmax_put(out, b, 9);
}

static int vmax_identity(const vmax_value *v, vmax_buf *out, int *nan, int depth) {
    size_t i;
    if (depth > 2 * VMAX_MAX_DEPTH) return 0;
    switch (v->type) {
    case VMAX_UNSIGNED: return vmax_identity_head(out, 0, v->u);
    case VMAX_NEGATIVE: return vmax_identity_head(out, 1, v->u);
    case VMAX_DATA:
    case VMAX_STRING:
        return vmax_identity_head(out, v->type == VMAX_DATA ? 2 : 3, v->n) && vmax_put(out, v->s, v->n);
    case VMAX_ARRAY:
        if (!vmax_identity_head(out, 4, v->n)) return 0;
        for (i = 0; i < v->n; ++i)
            if (!vmax_identity(&v->items[i], out, nan, depth + 1)) return 0;
        return 1;
    case VMAX_DICT: {
        vmax_buf tmp = {0, 0, 0};
        vmax_pair_ref *refs;
        int ok = 1;
        if (!vmax_identity_head(out, 5, v->n)) return 0;
        if (!v->n) return 1;
        if (!(refs = (vmax_pair_ref *)malloc(v->n * sizeof *refs))) return 0;
        for (i = 0; i < v->n && ok; ++i) {
            refs[i].at = tmp.n;
            ok = vmax_identity(&v->items[2 * i], &tmp, nan, depth + 1);
            refs[i].key = tmp.n - refs[i].at;
            ok = ok && vmax_identity(&v->items[2 * i + 1], &tmp, nan, depth + 1);
            refs[i].end = tmp.n;
        }
        if (ok) {
            for (i = 0; i < v->n; ++i) refs[i].base = tmp.p;
            qsort(refs, v->n, sizeof *refs, vmax_pair_cmp);
            for (i = 0; i < v->n && ok; ++i) ok = vmax_put(out, tmp.p + refs[i].at, refs[i].end - refs[i].at);
        }
        free(refs);
        free(tmp.p);
        return ok;
    }
    case VMAX_TAG:
        return vmax_identity_head(out, 6, v->u) && vmax_identity(v->items, out, nan, depth + 1);
    case VMAX_SIMPLE: return vmax_identity_head(out, 7, v->u);
    case VMAX_BOOL: return vmax_identity_head(out, 8, v->u);
    case VMAX_NULL: return vmax_identity_head(out, 9, 0);
    case VMAX_UNDEFINED: return vmax_identity_head(out, 10, 0);
    case VMAX_REAL: {
        double d = v->d == 0 ? 0 : v->d;
        uint64_t bits;
        if (d != d) *nan = 1;
        memcpy(&bits, &d, 8);
        return vmax_identity_head(out, 11, bits);
    }
    default:
        return 0;
    }
}

/* 1 when a and b are equal as vmax_identity compares them, -1 when vmax_identity has to decide. */
static int vmax_equal(const vmax_value *a, const vmax_value *b, int depth) {
    size_t i, j;
    if (depth > 2 * VMAX_MAX_DEPTH || a->type != b->type) return -1;
    switch (a->type) {
    case VMAX_DATA:
    case VMAX_STRING: return a->n == b->n && (!a->n || !memcmp(a->s, b->s, a->n)) ? 1 : -1;
    case VMAX_UNSIGNED:
    case VMAX_NEGATIVE:
    case VMAX_SIMPLE:
    case VMAX_BOOL: return a->u == b->u ? 1 : -1;
    case VMAX_NULL:
    case VMAX_UNDEFINED: return 1;
    case VMAX_REAL: return a->d == b->d ? 1 : -1;
    case VMAX_TAG: return a->u == b->u ? vmax_equal(a->items, b->items, depth + 1) : -1;
    case VMAX_ARRAY:
        if (a->n != b->n) return -1;
        for (i = 0; i < a->n; ++i)
            if (vmax_equal(&a->items[i], &b->items[i], depth + 1) != 1) return -1;
        return 1;
    case VMAX_DICT: {
        uint64_t used = 0;
        if (a->n != b->n || a->n > 64) return -1;
        for (i = 0; i < a->n; ++i) {
            for (j = 0; j < b->n; ++j)
                if (!(used >> j & 1) && vmax_equal(&a->items[2 * i], &b->items[2 * j], depth + 1) == 1 &&
                    vmax_equal(&a->items[2 * i + 1], &b->items[2 * j + 1], depth + 1) == 1)
                    break;
            if (j == b->n) return -1;
            used |= (uint64_t)1 << j;
        }
        return 1;
    }
    default: return -1;
    }
}

/* -1 out of memory, 0 different, 1 equal */
static int vmax_same(const vmax_value *a, const vmax_value *b) {
    vmax_buf x = {0, 0, 0}, y = {0, 0, 0};
    int nan = 0, result;
    if (vmax_equal(a, b, 0) == 1) return 1;
    if (!vmax_identity(a, &x, &nan, 0) || !vmax_identity(b, &y, &nan, 0)) result = -1;
    else result = !nan && x.n == y.n && !memcmp(x.p, y.p, x.n);
    free(x.p);
    free(y.p);
    return result;
}

static const char *vmax_unique_keys(const vmax_value *keys, size_t count, size_t step) {
    vmax_buf tmp = {0, 0, 0};
    vmax_pair_ref *refs;
    uint8_t *nan;
    size_t i;
    const char *error = NULL;
    if (count < 2) return NULL;
    refs = (vmax_pair_ref *)malloc(count * sizeof *refs);
    nan = (uint8_t *)calloc(count, 1);
    if (!refs || !nan) {
        free(refs);
        free(nan);
        return "out of memory";
    }
    for (i = 0; i < count && !error; ++i) {
        int has_nan = 0;
        refs[i].at = tmp.n;
        if (!vmax_identity(&keys[i * step], &tmp, &has_nan, 0)) error = "out of memory";
        refs[i].key = tmp.n - refs[i].at;
        refs[i].end = i;
        nan[i] = (uint8_t)has_nan;
    }
    if (!error) {
        for (i = 0; i < count; ++i) refs[i].base = tmp.p;
        qsort(refs, count, sizeof *refs, vmax_pair_cmp);
        for (i = 1; i < count && !error; ++i)
            if (!nan[refs[i].end] && !nan[refs[i - 1].end] && !vmax_pair_cmp(&refs[i], &refs[i - 1]))
                error = "duplicate CBOR map key";
    }
    free(refs);
    free(nan);
    free(tmp.p);
    return error;
}

typedef struct { vmax_value *items; size_t n, cap; } vmax_list;

static int vmax_list_push(vmax_list *l, const vmax_value *v) {
    if (l->n == l->cap) {
        size_t cap = l->cap ? 2 * l->cap : 8;
        vmax_value *items;
        if (cap > ((size_t)-1 / 2) / sizeof *items) return 0;
        items = (vmax_value *)realloc(l->items, cap * sizeof *items);
        if (!items) return 0;
        l->items = items;
        l->cap = cap;
    }
    l->items[l->n++] = *v;
    return 1;
}

static const char *vmax_list_finish(vmax_list *l, vmax_arena *a, vmax_value *out) {
    out->n = l->n;
    out->items = NULL;
    if (l->n) {
        out->items = (vmax_value *)vmax_alloc_array(a, l->n, sizeof(vmax_value));
        if (!out->items) {
            free(l->items);
            return "out of memory";
        }
        memcpy(out->items, l->items, l->n * sizeof(vmax_value));
    }
    free(l->items);
    return NULL;
}

static const char *vmax_cbor_item(vmax_reader *r, int depth, vmax_arena *a, vmax_value *out);

static const char *vmax_cbor_string(vmax_reader *r, unsigned major, unsigned info, int depth, vmax_arena *a,
                                    vmax_value *out) {
    uint64_t arg;
    int indefinite;
    const char *error = vmax_cbor_argument(r, info, &arg, &indefinite);
    if (error) return error;
    out->type = major == 2 ? VMAX_DATA : VMAX_STRING;
    if (!indefinite) {
        if (arg > r->n - r->at) return "CBOR length exceeds its data";
        out->s = r->p + r->at;
        out->n = (size_t)arg;
        r->at += out->n;
    } else {
        vmax_buf joined = {0, 0, 0};
        while (!vmax_cbor_break(r)) {
            vmax_value part;
            if ((error = vmax_cbor_item(r, depth + 1, a, &part))) break;
            if (part.type != out->type) { error = "bad indefinite CBOR string chunk"; break; }
            if (!vmax_put(&joined, part.s, part.n)) { error = "out of memory"; break; }
        }
        if (!error) {
            ++r->at;
            out->n = joined.n;
            out->s = NULL;
            if (joined.n) {
                uint8_t *copy = (uint8_t *)vmax_alloc(a, joined.n);
                if (!copy) error = "out of memory";
                else memcpy(copy, joined.p, joined.n);
                out->s = copy;
            }
        }
        free(joined.p);
        if (error) return error;
    }
    if (major == 3) {
        if (!vmax_utf8_valid(out->s, out->n)) return "invalid UTF-8 in CBOR text";
        if (out->n >= 3 && !memcmp(out->s, "\xef\xbb\xbf", 3)) {
            out->s += 3;
            out->n -= 3;
        }
    }
    return NULL;
}

static const char *vmax_cbor_item(vmax_reader *r, int depth, vmax_arena *a, vmax_value *out) {
    unsigned ib, major, info;
    uint64_t arg;
    int indefinite;
    const char *error;
    memset(out, 0, sizeof *out);
    if (depth > VMAX_MAX_DEPTH) return "CBOR nested too deeply";
    if (r->at >= r->n) return "truncated CBOR";
    ib = r->p[r->at++];
    major = ib >> 5;
    info = ib & 31;
    switch (major) {
    case 0:
    case 1:
        if ((error = vmax_cbor_argument(r, info, &arg, &indefinite))) return error;
        if (indefinite) return "indefinite CBOR integer";
        out->type = major ? VMAX_NEGATIVE : VMAX_UNSIGNED;
        out->u = arg;
        return NULL;
    case 2:
    case 3:
        return vmax_cbor_string(r, major, info, depth, a, out);
    case 4:
    case 5: {
        vmax_list list = {0, 0, 0};
        uint64_t i;
        if ((error = vmax_cbor_argument(r, info, &arg, &indefinite))) return error;
        if (!indefinite && arg > r->n - r->at) return "CBOR length exceeds its data";
        out->type = major == 4 ? VMAX_ARRAY : VMAX_DICT;
        for (i = 0; indefinite ? !vmax_cbor_break(r) : i < arg; ++i) {
            unsigned k;
            for (k = 0; k < (major == 5 ? 2u : 1u); ++k) {
                vmax_value item;
                if ((error = vmax_cbor_item(r, depth + 1, a, &item))) break;
                if (!vmax_list_push(&list, &item)) { error = "out of memory"; break; }
            }
            if (error) break;
        }
        if (error) {
            free(list.items);
            return error;
        }
        if (indefinite) ++r->at;
        if ((error = vmax_list_finish(&list, a, out))) return error;
        if (major == 5) {
            out->n /= 2;
            return vmax_unique_keys(out->items, out->n, 2);
        }
        return NULL;
    }
    case 6:
        if ((error = vmax_cbor_argument(r, info, &arg, &indefinite))) return error;
        if (indefinite) return "indefinite CBOR tag";
        out->type = VMAX_TAG;
        out->u = arg;
        if (!(out->items = (vmax_value *)vmax_alloc(a, sizeof(vmax_value)))) return "out of memory";
        return vmax_cbor_item(r, depth + 1, a, out->items);
    default:
        if (info < 20) {
            out->type = VMAX_SIMPLE;
            out->u = info;
        } else if (info == 20 || info == 21) {
            out->type = VMAX_BOOL;
            out->u = info == 21;
        } else if (info == 22) out->type = VMAX_NULL;
        else if (info == 23) out->type = VMAX_UNDEFINED;
        else if (info >= 24 && info <= 27) {
            unsigned width = 1u << (info - 24);
            uint64_t bits;
            if (r->n - r->at < width) return "truncated CBOR";
            bits = vmax_be(r->p + r->at, width);
            r->at += width;
            if (info == 24) {
                out->type = VMAX_SIMPLE;
                out->u = bits;
            } else {
                out->type = VMAX_REAL;
                out->width = 8;
                if (info == 25) out->d = vmax_half((unsigned)bits);
                else if (info == 26) {
                    uint32_t b32 = (uint32_t)bits;
                    float f;
                    memcpy(&f, &b32, 4);
                    out->d = f;
                } else memcpy(&out->d, &bits, 8);
            }
        } else if (info == 31) return "unexpected CBOR break";
        else return "reserved CBOR simple value";
        return NULL;
    }
}

static const char *vmax_cbor_decode(const uint8_t *p, size_t n, vmax_arena *a, vmax_value *out) {
    vmax_reader r;
    const char *error;
    r.p = p;
    r.n = n;
    r.at = 0;
    if ((error = vmax_cbor_item(&r, 0, a, out))) return error;
    return r.at == n ? NULL : "trailing bytes after CBOR";
}

/* SnapshotExtensions.skip: structure checks without building string values. */
static const char *vmax_cbor_skip(vmax_reader *r, int depth, vmax_arena *a) {
    unsigned tag, major;
    uint64_t arg, i;
    int indefinite;
    const char *error;
    if (depth > VMAX_MAX_DEPTH) return "CBOR nested too deeply";
    if (r->at >= r->n) return "truncated CBOR";
    tag = r->p[r->at++];
    major = tag >> 5;
    if (major == 4 || major == 5) {
        vmax_list keys = {0, 0, 0};
        if ((error = vmax_cbor_argument(r, tag & 31, &arg, &indefinite))) return error;
        if (!indefinite && arg > r->n - r->at) return "CBOR length exceeds its data";
        for (i = 0; !error && (indefinite ? !vmax_cbor_break(r) : i < arg); ++i) {
            if (major == 5) {
                vmax_value key;
                if ((error = vmax_cbor_item(r, depth + 1, a, &key))) break;
                if (!vmax_list_push(&keys, &key)) { error = "out of memory"; break; }
            }
            error = vmax_cbor_skip(r, depth + 1, a);
        }
        if (!error && indefinite) ++r->at;
        if (!error) error = vmax_unique_keys(keys.items, keys.n, 1);
        free(keys.items);
        return error;
    }
    if (major == 6) {
        if ((error = vmax_cbor_argument(r, tag & 31, &arg, &indefinite))) return error;
        if (indefinite) return "indefinite CBOR tag";
        return vmax_cbor_skip(r, depth + 1, a);
    }
    if (major == 2 && (tag & 31) != 31) {
        if ((error = vmax_cbor_argument(r, tag & 31, &arg, &indefinite))) return error;
        if (arg > r->n - r->at) return "CBOR length exceeds its data";
        r->at += (size_t)arg;
        return NULL;
    }
    {
        vmax_value ignored;
        --r->at;
        return vmax_cbor_item(r, depth, a, &ignored);
    }
}

/* CBOR.intValue */
static int vmax_cbor_int(const vmax_value *v, int64_t *out) {
    if (v->type == VMAX_UNSIGNED && v->u <= (uint64_t)INT64_MAX) *out = (int64_t)v->u;
    else if (v->type == VMAX_NEGATIVE && v->u <= (uint64_t)INT64_MAX) *out = -1 - (int64_t)v->u;
    else if (v->type == VMAX_REAL && v->d > -9.0e15 && v->d < 9.0e15 && v->d == (double)(int64_t)v->d)
        *out = (int64_t)v->d;
    else return 0;
    return 1;
}

/* The reference encoder: shortest heads, maps sorted by encoded key bytes, shortest exact float. */
static int vmax_cbor_head(vmax_buf *out, unsigned major, uint64_t arg) {
    uint8_t b[9];
    unsigned n, i;
    if (arg < 24) {
        b[0] = (uint8_t)(major << 5 | arg);
        return vmax_put(out, b, 1);
    }
    n = arg <= 0xff ? 1 : arg <= 0xffff ? 2 : arg <= 0xffffffffu ? 4 : 8;
    b[0] = (uint8_t)(major << 5 | (n == 1 ? 24 : n == 2 ? 25 : n == 4 ? 26 : 27));
    for (i = 0; i < n; ++i) b[1 + i] = (uint8_t)(arg >> (8 * (n - 1 - i)));
    return vmax_put(out, b, n + 1);
}

static int vmax_half_bits(double d, unsigned *half) {
    float f = (float)d;
    uint32_t bits, mant, full, shift;
    unsigned sign;
    int exp, e;
    if ((double)f != d) return 0;
    memcpy(&bits, &f, 4);
    sign = (bits >> 16) & 0x8000;
    exp = (int)((bits >> 23) & 0xff);
    mant = bits & 0x7fffff;
    if (exp == 0xff) {
        if (mant) return 0;
        *half = sign | 0x7c00;
        return 1;
    }
    if (exp == 0) {
        if (mant) return 0;
        *half = sign;
        return 1;
    }
    e = exp - 127;
    if (e > 15) return 0;
    if (e >= -14) {
        if (mant & 0x1fff) return 0;
        *half = sign | (unsigned)(e + 15) << 10 | (unsigned)(mant >> 13);
        return 1;
    }
    if (e < -24) return 0;
    full = mant | 0x800000;
    shift = (uint32_t)(-(e + 1));
    if (full & ((UINT32_C(1) << shift) - 1)) return 0;
    *half = sign | (unsigned)(full >> shift);
    return 1;
}

static int vmax_cbor_encode(const vmax_value *v, vmax_buf *out, int depth) {
    size_t i;
    if (depth > 2 * VMAX_MAX_DEPTH) return 0;
    switch (v->type) {
    case VMAX_UNSIGNED: return vmax_cbor_head(out, 0, v->u);
    case VMAX_NEGATIVE: return vmax_cbor_head(out, 1, v->u);
    case VMAX_DATA:
    case VMAX_STRING:
        return vmax_cbor_head(out, v->type == VMAX_DATA ? 2 : 3, v->n) && vmax_put(out, v->s, v->n);
    case VMAX_ARRAY:
        if (!vmax_cbor_head(out, 4, v->n)) return 0;
        for (i = 0; i < v->n; ++i)
            if (!vmax_cbor_encode(&v->items[i], out, depth + 1)) return 0;
        return 1;
    case VMAX_DICT: {
        vmax_buf tmp = {0, 0, 0};
        vmax_pair_ref *refs;
        int ok = 1;
        if (!vmax_cbor_head(out, 5, v->n)) return 0;
        if (!v->n) return 1;
        if (!(refs = (vmax_pair_ref *)malloc(v->n * sizeof *refs))) return 0;
        for (i = 0; i < v->n && ok; ++i) {
            refs[i].at = tmp.n;
            ok = vmax_cbor_encode(&v->items[2 * i], &tmp, depth + 1);
            refs[i].key = tmp.n - refs[i].at;
            ok = ok && vmax_cbor_encode(&v->items[2 * i + 1], &tmp, depth + 1);
            refs[i].end = tmp.n;
        }
        if (ok) {
            for (i = 0; i < v->n; ++i) refs[i].base = tmp.p;
            qsort(refs, v->n, sizeof *refs, vmax_pair_cmp);
            for (i = 0; i < v->n && ok; ++i) ok = vmax_put(out, tmp.p + refs[i].at, refs[i].end - refs[i].at);
        }
        free(refs);
        free(tmp.p);
        return ok;
    }
    case VMAX_TAG: return vmax_cbor_head(out, 6, v->u) && vmax_cbor_encode(v->items, out, depth + 1);
    case VMAX_SIMPLE:
        if (v->u < 24) return vmax_putc(out, (int)(0xe0 | v->u));
        return vmax_putc(out, 0xf8) && vmax_putc(out, (int)v->u);
    case VMAX_BOOL: return vmax_putc(out, v->u ? 0xf5 : 0xf4);
    case VMAX_NULL: return vmax_putc(out, 0xf6);
    case VMAX_UNDEFINED: return vmax_putc(out, 0xf7);
    case VMAX_REAL: {
        unsigned half;
        float f = (float)v->d;
        uint8_t b[9];
        if (v->d != v->d) return vmax_put(out, "\xf9\x7e\x00", 3);
        if (vmax_half_bits(v->d, &half)) {
            b[0] = 0xf9;
            b[1] = (uint8_t)(half >> 8);
            b[2] = (uint8_t)half;
            return vmax_put(out, b, 3);
        }
        if ((double)f == v->d) {
            uint32_t bits;
            memcpy(&bits, &f, 4);
            b[0] = 0xfa;
            for (i = 0; i < 4; ++i) b[1 + i] = (uint8_t)(bits >> (24 - 8 * i));
            return vmax_put(out, b, 5);
        } else {
            uint64_t bits;
            memcpy(&bits, &v->d, 8);
            b[0] = 0xfb;
            for (i = 0; i < 8; ++i) b[1 + i] = (uint8_t)(bits >> (56 - 8 * i));
            return vmax_put(out, b, 9);
        }
    }
    default:
        return 0;
    }
}

/* Object files */

#define VMAX_4CC(s) ((uint32_t)(uint8_t)(s)[0] | (uint32_t)(uint8_t)(s)[1] << 8 | \
                     (uint32_t)(uint8_t)(s)[2] << 16 | (uint32_t)(uint8_t)(s)[3] << 24)
#define VMAX_CHUNK_VOXELS 32768

/* inflated: bytes inflated from compressed records and original streams, as a scene counts them. room: the scene
 * budget left when the file began, UINT64_MAX outside a scene; a scene's own context has room 1 GiB. file: what one
 * object file may inflate to, 1 GiB unless a history read raises it. history: the refusal then names the option. */
/* scratch, when not NULL, holds each voxel blob while its checksum is checked, and the object keeps no voxels. */
typedef struct { vmax_arena *a; size_t budget; uint64_t inflated, room, file; int history; uint8_t *scratch; } vmax_ctx;
/* The budget refusals. A caller that knows the max_decoded it passed can print " past N MiB" in place of
 * " past max_decoded", as vmax_summary does, to give the same text as the Python and Rust readers. */
static const char vmax_scene_over[] =
    "scene data inflates past max_decoded; pass a larger max_decoded (--max-decoded-mib) to read it";
static const char vmax_history_over[] =
    "history inflates past max_decoded; pass a larger max_decoded (--max-decoded-mib) to read it";
/* An SDAT run keeps its stored bytes until a snapshot first reaches it; p is NULL until then. */
typedef struct { uint32_t type; const uint8_t *p; size_t n; const uint8_t *stored; size_t stored_n; unsigned codec; } vmax_rec;

static const char *vmax_spend(vmax_ctx *c, size_t count, size_t size) {
    if (size && count > c->budget / size) return "decoded size exceeds the reader's budget";
    c->budget -= count * size;
    return NULL;
}

static const char *vmax_keep(vmax_ctx *c, vmax_buf *b, const uint8_t **out, size_t *n) {
    *n = b->n;
    *out = b->p ? b->p : (const uint8_t *)"";
    if (b->p && !vmax_adopt(c->a, b->p)) return "out of memory";
    return NULL;
}

static const char *vmax_lzfse(const uint8_t *src, size_t n, vmax_buf *out, size_t limit) {
    size_t end;
    return vmax_lzfse_to(src, n, out, limit, &end);
}

/* A stream with no declared size decodes up to its usual limit, or to the scene budget left if that is lower. Stopped
 * by the scene budget, it spends that budget, so the scene fails after this object. */
static const char *vmax_unsized_lzfse(vmax_ctx *c, const uint8_t *src, size_t n, size_t limit, vmax_buf *b, size_t *end) {
    uint64_t left = c->room > c->inflated ? c->room - c->inflated : 0;
    const char *error = vmax_lzfse_to(src, n, b, left < limit ? (size_t)left : limit, end);
    if (error == vmax_over_limit && left < limit) c->inflated = c->room + 1;
    return error;
}

/* An LZFSE stream up to its end marker. Bytes after it are ignored, as Apple's stream decoder ignores them, unless
 * the stream must fill its record (an implicit-length compact META). */
static const char *vmax_inflate_lzfse(vmax_ctx *c, const uint8_t *src, size_t n, size_t limit, int whole,
                                      const uint8_t **out, size_t *out_n) {
    vmax_buf b = {0, 0, 0};
    size_t end = 0;
    const char *error;
    if (limit > c->budget) limit = c->budget;
    if ((error = vmax_unsized_lzfse(c, src, n, limit, &b, &end)) ||
        (whole && end != n && (error = "metadata stream length"))) {
        free(b.p);
        return error;
    }
    c->budget -= b.n;
    return vmax_keep(c, &b, out, out_n);
}

/* Codec.decompress */
/* own, when not NULL, receives a decoded buffer from malloc for the caller to free instead of the object keeping it. */
static const char *vmax_decode_record(vmax_ctx *c, const uint8_t *src, size_t n, uint64_t raw, unsigned codec,
                                      const uint8_t **out, size_t *out_n, vmax_buf *own) {
    const char *error;
    if (raw > VMAX_LIMIT) return "declared raw length exceeds 1 GiB";
    if (codec == VMAX_RAW) {
        if (n != raw) return "stored length differs from raw length";
        *out = src;
        *out_n = n;
        return NULL;
    }
    if (codec != VMAX_LZ4 && codec != VMAX_LZFSE) return "unsupported codec";
    *out = src;
    *out_n = 0;
    if (!raw) return NULL;
    if ((error = vmax_spend(c, (size_t)raw, 1))) return error;
    {
        vmax_buf b = {0, 0, 0};
        if (!(b.p = (uint8_t *)malloc((size_t)raw + 1))) return "out of memory";
        b.cap = (size_t)raw + 1;
        if (codec == VMAX_LZ4) {
            b.n = (size_t)raw;
            error = vmax_lz4(src, n, b.p, (size_t)raw);
        } else if (!(error = vmax_lzfse(src, n, &b, (size_t)raw)) && b.n != raw)
            error = "LZFSE stream shorter than declared";
        if (error) {
            free(b.p);
            return error;
        }
        if (!own) return vmax_keep(c, &b, out, out_n);
        *own = b;
        *out = b.p;
        *out_n = b.n;
        return NULL;
    }
}

static const char *vmax_decompress(vmax_ctx *c, const uint8_t *src, size_t n, uint64_t raw, unsigned codec,
                                   const uint8_t **out, size_t *out_n) {
    return vmax_decode_record(c, src, n, raw, codec, out, out_n, NULL);
}

typedef struct { vmax_rec *r; size_t n, cap; } vmax_recs;

static const char *vmax_push_rec(vmax_recs *l, uint32_t type, const uint8_t *p, size_t n) {
    if (l->n == l->cap) {
        size_t cap = l->cap ? 2 * l->cap : 8;
        vmax_rec *r = (vmax_rec *)realloc(l->r, cap * sizeof *r);
        if (!r) return "out of memory";
        l->r = r;
        l->cap = cap;
    }
    memset(&l->r[l->n], 0, sizeof *l->r);
    l->r[l->n].type = type;
    l->r[l->n].p = p;
    l->r[l->n].n = n;
    ++l->n;
    return NULL;
}

/* Checked as each record is framed, before anything inflates: at most one META, SIDX and mask record, SDAT runs of
 * 1 byte to 1 MiB, at most 1 GiB declared across the compressed records, and no more than the scene budget left. */
static const char *vmax_gate_check(vmax_ctx *c, unsigned *seen, uint32_t type, uint64_t raw, int inflated) {
    unsigned bit = type == VMAX_4CC("META") ? 1 : type == VMAX_4CC("SIDX") ? 2 : type == VMAX_4CC("SDAT") ? 0 : 4;
    if (!bit && (!raw || raw > (1u << 20))) return "invalid snapshot run length";
    if (*seen & bit) return "duplicate record";
    *seen |= bit;
    if (!inflated) return NULL;
    if (raw > c->file - c->inflated) return c->history ? vmax_history_over : "records inflate past 1 GiB";
    c->inflated += raw;
    return c->inflated > c->room ? vmax_scene_over : NULL;
}

/* SDAT and mask records stay compressed until a snapshot needs them. */
static const char *vmax_add_record(vmax_ctx *c, vmax_recs *l, uint32_t type, const uint8_t *stored, size_t stored_n,
                                   uint64_t raw, unsigned codec) {
    const uint8_t *payload;
    size_t size;
    const char *error;
    if (type != VMAX_4CC("SDAT") && type != VMAX_4CC("MASK") && type != VMAX_4CC("SMSK")) {
        if ((error = vmax_decompress(c, stored, stored_n, raw, codec, &payload, &size))) return error;
        return vmax_push_rec(l, type, payload, size);
    }
    if ((error = vmax_push_rec(l, type, codec == VMAX_RAW && stored_n == raw ? stored : NULL, (size_t)raw))) return error;
    l->r[l->n - 1].stored = stored;
    l->r[l->n - 1].stored_n = stored_n;
    l->r[l->n - 1].codec = codec;
    return NULL;
}

static const char *vmax_compact(vmax_ctx *c, const uint8_t *d, size_t n, unsigned kind, vmax_recs *out) {
    static const char names[6][5] = {"NONE", "META", "SIDX", "SDAT", "SMSK", "MASK"};
    size_t at = 0;
    vmax_record r;
    unsigned seen = 0;
    if ((unsigned)(d[4] >> 6) != kind) return "object file of the other kind";
    do {
        const uint8_t *payload;
        size_t size;
        uint32_t type;
        const char *error;
        if (!vmax_next(d, n, &at, &r)) return "malformed compact record";
        if (r.type == VMAX_NONE) continue;
        type = VMAX_4CC(names[r.type]);
        if (r.decoded_size == VMAX_UNKNOWN_SIZE) {
            if (r.size < 8) return "short metadata stream";
            if ((error = vmax_inflate_lzfse(c, r.stored, r.size, (size_t)(c->file - c->inflated), 1, &payload, &size)) ||
                (error = vmax_gate_check(c, &seen, type, size, 1)) || (error = vmax_push_rec(out, type, payload, size)))
                return error;
        } else if ((error = vmax_gate_check(c, &seen, type, r.decoded_size, r.codec != VMAX_RAW)) ||
                   (error = vmax_add_record(c, out, type, r.stored, r.size, r.decoded_size, r.codec)))
            return error;
    } while (r.more);
    return NULL;
}

static int vmax_known(uint32_t type, unsigned kind) {
    return (kind == VMAX_CONTENTS && type == VMAX_4CC("META")) || type == VMAX_4CC("SIDX") ||
           type == VMAX_4CC("SDAT") || type == VMAX_4CC("SMSK") || type == VMAX_4CC("MASK");
}

/* SPEC §10 fixed-header framing */
static const char *vmax_fixed(vmax_ctx *c, const uint8_t *d, size_t n, unsigned kind, vmax_recs *out) {
    size_t at = 32;
    uint32_t count, i;
    unsigned seen = 0;
    if (n < 32) return "truncated container header";
    if (vmax_le16(d + 4) > 2) return "newer container major version";
    if (!VMAX_CHECKSUM_OK(vmax_crc32c(d, 28, 0), vmax_le32(d + 28))) return "container header checksum mismatch";
    if (vmax_le32(d + 8) != VMAX_4CC(kind == VMAX_CONTENTS ? "OBJC" : "OSNP")) return "object file of the other kind";
    count = vmax_le32(d + 24);
    if (count > (n - 32) / 32) return "record count exceeds the data";
    for (i = 0; i < count; ++i) {
        uint32_t type, flags, crc;
        uint64_t stored, raw;
        const uint8_t *p;
        size_t pad;
        const char *error;
        if (n - at < 32) return "truncated record header";
        type = vmax_le32(d + at);
        flags = vmax_le32(d + at + 4);
        stored = vmax_le64(d + at + 8);
        raw = vmax_le64(d + at + 16);
        crc = vmax_le32(d + at + 24);
        if (stored > n - at - 32 || raw >= (UINT64_C(1) << 40)) return "truncated record payload";
        p = d + at + 32;
        at += 32 + (size_t)stored;
        pad = (8 - (size_t)(stored % 8)) % 8;
        at += pad < n - at ? pad : n - at;
        if ((flags & 1) && !vmax_known(type, kind)) return "unknown critical record";
        if (!VMAX_CHECKSUM_OK(vmax_crc32c(p, (size_t)stored, 0), crc)) return "record checksum mismatch";
        if (((flags >> 8) & 0xff) > 3) return "unknown codec id";
        if (!(flags & 2) && raw != stored) return "record raw length differs from stored length";
        if (!vmax_known(type, kind)) continue;
        if ((error = vmax_gate_check(c, &seen, type, raw, flags & 2)) ||
            (error = vmax_add_record(c, out, type, p, (size_t)stored, raw, flags & 2 ? (flags >> 8) & 0xff : VMAX_RAW)))
            return error;
    }
    return NULL;
}

/* Snapshot runs: SIDX, SDAT, MASK and SMSK (SPEC §5-8) */

static int vmax_zigzag(vmax_reader *r, int64_t *v) {
    uint64_t u = 0;
    unsigned shift;
    for (shift = 0; shift <= 63; shift += 7) {
        unsigned b;
        if (r->at >= r->n) return 0;
        b = r->p[r->at++];
        if (shift == 63 && b > 1) return 0;
        u |= (uint64_t)(b & 127) << shift;
        if (b < 128) {
            *v = (int64_t)(u >> 1) ^ -(int64_t)(u & 1);
            return 1;
        }
    }
    return 0;
}

static int vmax_stats_vector(vmax_reader *r, unsigned flags, unsigned ordinal, int64_t v[4]) {
    if (!vmax_zigzag(r, &v[3])) return 0;
    if (!(flags & (1u << (8 + ordinal)))) {
        v[0] = v[3] & 4681;
        v[1] = v[3] & 9362;
        v[2] = v[3] & 18724;
        return 1;
    }
    return vmax_zigzag(r, &v[0]) && vmax_zigzag(r, &v[1]) && vmax_zigzag(r, &v[2]);
}

static const char *vmax_read_stats(vmax_reader *r, vmax_stats *s) {
    unsigned flags, n, axis;
    if (r->n - r->at < 2) return "truncated snapshot statistics";
    flags = vmax_le16(r->p + r->at);
    r->at += 2;
    n = 4 + (flags & 1) + ((flags >> 1) & 1);
    if ((flags & 128) || (flags >> (8 + n)) || ((flags & 64) && !(flags & 4))) return "invalid snapshot statistics flags";
    memset(s, 0, sizeof *s);
    if (!vmax_zigzag(r, &s->count) || !vmax_zigzag(r, &s->selected_count) || !vmax_zigzag(r, &s->extent_order) ||
        !vmax_stats_vector(r, flags, 0, s->min) || !vmax_stats_vector(r, flags, 1, s->max) ||
        !vmax_stats_vector(r, flags, 2, s->selected_min) || !vmax_stats_vector(r, flags, 3, s->selected_max))
        return "invalid snapshot statistic";
    memcpy(s->extent_min, s->min, sizeof s->min);
    memcpy(s->extent_max, s->max, sizeof s->max);
    if ((flags & 1) && !vmax_stats_vector(r, flags, 4, s->extent_min)) return "invalid snapshot statistic";
    if ((flags & 2) && !vmax_stats_vector(r, flags, n - 1, s->extent_max)) return "invalid snapshot statistic";
    if (flags & 4) {
        s->has_region = 1;
        s->flat = (flags & 64) != 0;
        for (axis = 0; axis < 3; ++axis)
            if (!vmax_zigzag(r, &s->region_min[axis]) || !vmax_zigzag(r, &s->region_max[axis]))
                return "invalid snapshot statistic";
    }
    if ((flags & 8) && (s->has_position_sum = 1) &&
        (!vmax_zigzag(r, &s->position_sum[0]) || !vmax_zigzag(r, &s->position_sum[1]) || !vmax_zigzag(r, &s->position_sum[2])))
        return "invalid snapshot statistic";
    if ((flags & 16) && (s->has_extent_count = 1) && !vmax_zigzag(r, &s->extent_count)) return "invalid snapshot statistic";
    if ((flags & 32) && (s->has_selected_position_sum = 1) &&
        (!vmax_zigzag(r, &s->selected_position_sum[0]) || !vmax_zigzag(r, &s->selected_position_sum[1]) ||
         !vmax_zigzag(r, &s->selected_position_sum[2])))
        return "invalid snapshot statistic";
    return NULL;
}

static const char *vmax_read_extensions(vmax_ctx *c, const uint8_t *p, size_t n, vmax_snapshot *snaps, size_t count) {
    vmax_reader r;
    unsigned tag;
    uint64_t arg, i;
    int indefinite;
    const char *error;
    if (!n) return NULL;
    r.p = p;
    r.n = n;
    r.at = 1;
    tag = p[0];
    if (tag >> 5 != 5) return "malformed snapshot extensions";
    if ((error = vmax_cbor_argument(&r, tag & 31, &arg, &indefinite))) return error;
    if (!indefinite && arg > r.n - r.at) return "CBOR length exceeds its data";
    for (i = 0; indefinite ? !vmax_cbor_break(&r) : i < arg; ++i) {
        vmax_value key;
        int64_t k;
        size_t start;
        if ((error = vmax_cbor_item(&r, 1, c->a, &key))) return error;
        if (!vmax_cbor_int(&key, &k) || k < 0 || (uint64_t)k >= count || snaps[k].extras || r.at >= r.n ||
            r.p[r.at] >> 5 != 5)
            return "malformed snapshot extension index";
        start = r.at;
        if ((error = vmax_cbor_skip(&r, 1, c->a))) return error;
        snaps[k].extras = p + start;
        snaps[k].extras_size = r.at - start;
    }
    if (indefinite) ++r.at;
    return r.at == n ? NULL : "trailing snapshot extensions";
}

static const char *vmax_mask_mode(vmax_ctx *c, vmax_reader *r, unsigned mode, int prev, const uint8_t *prev_bytes,
                                  int *state, const uint8_t **bytes) {
    unsigned count, i;
    int last = -1;
    uint8_t *data;
    *bytes = NULL;
    if (mode == 0) {
        *state = VMAX_MASK_ABSENT;
        return NULL;
    }
    if (mode == 1) {
        *state = VMAX_MASK_EMPTY;
        return NULL;
    }
    if (mode == 2) {
        if (prev != VMAX_MASK_PRESENT) return "invalid repeated mask";
        *state = prev;
        *bytes = prev_bytes;
        return NULL;
    }
    *state = VMAX_MASK_PRESENT;
    if (r->at >= r->n) return "truncated layer mask";
    count = r->p[r->at++];
    if (count == 255) {
        if (r->n - r->at < 256) return "truncated layer mask";
        *bytes = r->p + r->at;
        r->at += 256;
        return NULL;
    }
    if (count >= 128) return "invalid layer mask length";
    if (!(data = (uint8_t *)vmax_alloc(c->a, 256))) return "out of memory";
    memset(data, 0, 256);
    for (i = 0; i < count; ++i) {
        unsigned index, value;
        if (r->n - r->at < 2) return "truncated layer mask";
        index = r->p[r->at++];
        value = r->p[r->at++];
        if ((int)index <= last || !value) return "invalid sparse layer mask";
        data[index] = (uint8_t)value;
        last = (int)index;
    }
    *bytes = data;
    return NULL;
}

static const char *vmax_read_masks(vmax_ctx *c, const vmax_rec *rec, int compact, vmax_snapshot *snaps, size_t count) {
    const char *error;
    size_t i;
    if (compact) {
        vmax_reader r;
        vmax_snapshot *prev = NULL;
        r.p = rec->p;
        r.n = rec->n;
        r.at = 0;
        for (i = 0; i < count; ++i) {
            unsigned flags;
            vmax_snapshot *s = &snaps[i];
            if (r.at >= r.n) return "truncated layer masks";
            flags = r.p[r.at++];
            if (flags >= 16) return "invalid layer mask flags";
            if ((error = vmax_mask_mode(c, &r, flags & 3, prev ? prev->mask[0] : VMAX_MASK_ABSENT,
                                        prev ? prev->mask_bytes[0] : NULL, &s->mask[0], &s->mask_bytes[0])) ||
                (error = vmax_mask_mode(c, &r, flags >> 2, prev ? prev->mask[1] : VMAX_MASK_ABSENT,
                                        prev ? prev->mask_bytes[1] : NULL, &s->mask[1], &s->mask_bytes[1])))
                return error;
            prev = s->mask[0] || s->mask[1] ? s : NULL;
        }
        return r.at == r.n ? NULL : "trailing layer mask bytes";
    } else {
        vmax_value table;
        if ((error = vmax_cbor_decode(rec->p, rec->n, c->a, &table))) return error;
        if (table.type != VMAX_DICT) return "malformed SMSK table";
        for (i = 0; i < table.n; ++i) {
            const vmax_value *key = &table.items[2 * i], *pair = &table.items[2 * i + 1];
            vmax_snapshot *s;
            unsigned k;
            if (key->type != VMAX_UNSIGNED || key->u >= count) return "malformed SMSK snapshot index";
            s = &snaps[key->u];
            if (pair->type != VMAX_ARRAY || pair->n != 2) return "malformed snapshot layer masks";
            for (k = 0; k < 2; ++k) {
                const vmax_value *m = &pair->items[k];
                if (m->type == VMAX_NULL) continue;
                if (m->type != VMAX_DATA || (m->n && m->n != 256)) return "malformed snapshot layer masks";
                s->mask[k] = m->n ? VMAX_MASK_PRESENT : VMAX_MASK_EMPTY;
                s->mask_bytes[k] = m->n ? m->s : NULL;
            }
            if (!s->mask[0] && !s->mask[1]) return "malformed snapshot layer masks";
        }
        return NULL;
    }
}

/* count indices of bits each, a byte at a time, through a 16-entry table; returns a bit for each index seen. */
static unsigned vmax_indices(const uint8_t *packed, size_t count, unsigned bits, const uint8_t *table, uint8_t *out) {
    unsigned seen = 0, mask = (1u << bits) - 1, per = 8 / bits, b, j;
    size_t i;
    if (bits == 4)
        for (i = 0; i < count / 2; ++i, out += 2) {
            b = packed[i];
            seen |= 1u << (b & 15) | 1u << (b >> 4);
            out[0] = table[b & 15];
            out[1] = table[b >> 4];
        }
    else
        for (i = 0; i < count / per; ++i, out += per)
            for (b = packed[i], j = 0; j < per; ++j, b >>= bits) {
                seen |= 1u << (b & mask);
                out[j] = table[b & mask];
            }
    for (b = count % per ? packed[i] : 0, j = 0; j < count % per; ++j, b >>= bits) {
        seen |= 1u << (b & mask);
        out[j] = table[b & mask];
    }
    return seen;
}

/* VoxelPlanes / VXVoxelBytes.c */
static size_t vmax_unpack_plane(const uint8_t *in, size_t length, size_t count, uint8_t *out) {
    unsigned entries, bits, seen;
    size_t encoded;
    uint8_t table[16] = {0};
    if (!length) return 0;
    entries = in[0];
    if (!entries) {
        if (length - 1 < count) return 0;
        memcpy(out, in + 1, count);
        return 1 + count;
    }
    if (entries > 16 || length < 1 + entries) return 0;
    bits = entries == 1 ? 0 : entries == 2 ? 1 : entries <= 4 ? 2 : 4;
    encoded = (count * bits + 7) / 8;
    if (length - 1 - entries < encoded) return 0;
    if (!bits) {
        memset(out, in[1], count);
        return 1 + entries;
    }
    memcpy(table, in + 1, entries);
    seen = vmax_indices(in + 1 + entries, count, bits, table, out);
    return seen >> entries ? 0 : 1 + entries + encoded;
}

static const char *vmax_unpack(const uint8_t *in, size_t length, size_t count, size_t occupied, uint8_t *pairs) {
    int sparse = occupied != count;
    size_t mask = sparse ? (count + 7) / 8 : 0, layers, colours, next = 0, byte, i;
    uint8_t *planes;
    const char *error = NULL;
    if (length < mask + 2 || length > mask + 2 * occupied + 2) return "invalid packed snapshot length";
    if (!(planes = (uint8_t *)malloc(2 * occupied + 2))) return "out of memory";
    layers = vmax_unpack_plane(in + mask, length - mask, occupied, planes);
    colours = layers ? vmax_unpack_plane(in + mask + layers, length - mask - layers, occupied, planes + occupied) : 0;
    if (!colours || layers + colours != length - mask) error = "invalid snapshot planes";
    else if (!sparse) {
        for (i = 0; i < count; ++i) {
            pairs[2 * i] = planes[i];
            pairs[2 * i + 1] = planes[count + i];
        }
    } else {
        memset(pairs, 0, 2 * count);
        for (byte = 0; byte < mask && !error; ++byte) {
            unsigned bit, bits = in[byte];
            if (bits == 255 && occupied - next >= 8 && count - 8 * byte >= 8) {
                for (bit = 0, i = 8 * byte; bit < 8; ++bit, ++i, ++next) {
                    pairs[2 * i] = planes[next];
                    pairs[2 * i + 1] = planes[occupied + next];
                }
                continue;
            }
            for (bit = 0; bits >> bit; ++bit) {
                size_t index = 8 * byte + bit;
                if (!(bits >> bit & 1)) continue;
                if (next >= occupied || index >= count) {
                    error = "invalid snapshot occupancy bitmap";
                    break;
                }
                pairs[2 * index] = planes[next];
                pairs[2 * index + 1] = planes[occupied + next++];
            }
        }
        if (!error && next != occupied) error = "invalid snapshot occupancy bitmap";
    }
    free(planes);
    return error;
}

static const char *vmax_pair_runs(const uint8_t *in, size_t length, uint8_t *out, size_t count) {
    size_t cursor = 0, used = 0;
    while (cursor < length) {
        unsigned token = 0, shift = 0;
        size_t run, i;
        for (;;) {
            unsigned b;
            if (cursor == length || shift > 14) return "invalid voxel pair runs";
            b = in[cursor++];
            token |= (b & 127u) << shift;
            if (b < 128) break;
            shift += 7;
        }
        run = 1 + (token >> 1);
        if (run > count - used) return "invalid voxel pair runs";
        if (token & 1) {
            if (length - cursor < 2) return "invalid voxel pair runs";
            for (i = used; i < used + run; ++i) {
                out[2 * i] = in[cursor];
                out[2 * i + 1] = in[cursor + 1];
            }
            cursor += 2;
        } else memset(out + 2 * used, 0, 2 * run);
        used += run;
    }
    return used == count ? NULL : "invalid voxel pair runs";
}

typedef struct {
    size_t offset, length, start, block;
    uint32_t count, occupied, crc;
    unsigned mode;
    const uint8_t *bytes;
} vmax_blob;

/* transient: run->p is freed after its last snapshot, so stored pairs are copied rather than pointed to. */
static const char *vmax_expand(vmax_ctx *c, const vmax_rec *run, vmax_blob *b, int transient) {
    const uint8_t *packed = run->p + b->start;
    uint8_t *out;
    const char *error;
    if (b->mode == 4 && (!transient || c->scratch)) out = (uint8_t *)packed;
    else if (b->mode == 4) {
        if (!(out = (uint8_t *)malloc(2 * (size_t)b->count)) || !vmax_adopt(c->a, out)) return "out of memory";
        memcpy(out, packed, 2 * (size_t)b->count);
    } else {
        if ((error = vmax_spend(c, b->count, 2))) return error;
        if (c->scratch) out = c->scratch;
        else if (!(out = (uint8_t *)malloc(2 * (size_t)b->count)) || !vmax_adopt(c->a, out)) return "out of memory";
        error = b->mode == 5 ? vmax_pair_runs(packed, b->length, out, b->count)
                             : vmax_unpack(packed, b->length, b->count, b->occupied, out);
        if (error) return error;
    }
    if (!VMAX_CHECKSUM_OK(vmax_crc32c(out, 2 * (size_t)b->count, 0), b->crc)) return "snapshot voxel checksum mismatch";
    b->bytes = c->scratch ? NULL : out;
    return NULL;
}

static const char *vmax_runs(vmax_ctx *c, const vmax_recs *recs, vmax_object *o) {
    const vmax_rec *sidx = NULL, *mask = NULL;
    vmax_rec *runs = NULL;
    size_t *ends = NULL, n_sidx = 0, n_masks = 0, n_runs = 0, i, count, total = 0, next = 0, n_blobs = 0;
    vmax_blob *blobs = NULL;
    vmax_reader r;
    const char *error = NULL;
    for (i = 0; i < recs->n; ++i) {
        uint32_t t = recs->r[i].type;
        if (t == VMAX_4CC("SIDX")) sidx = &recs->r[i], ++n_sidx;
        else if (t == VMAX_4CC("SDAT")) ++n_runs;
        else if (t == VMAX_4CC("MASK") || t == VMAX_4CC("SMSK")) mask = &recs->r[i], ++n_masks;
    }
    if (!n_sidx && !n_runs && !n_masks) return NULL;
    if (n_sidx != 1 || sidx->n < 4) return "malformed snapshot index";
    count = vmax_le32(sidx->p);
    if (count > (sidx->n - 4) / 35) return "malformed snapshot descriptor count";
    if ((error = vmax_spend(c, count, sizeof(vmax_snapshot)))) return error;
    if (count && !(o->snapshots = (vmax_snapshot *)vmax_alloc_array(c->a, count, sizeof(vmax_snapshot))))
        return "out of memory";
    o->snapshot_count = count;
    r.p = sidx->p;
    r.n = sidx->n;
    r.at = 4 + 26 * count;
    for (i = 0; i < count; ++i)
        if ((error = vmax_read_stats(&r, &o->snapshots[i].stats))) return error;
    if ((error = vmax_read_extensions(c, r.p + r.at, r.n - r.at, o->snapshots, count))) return error;
    if (n_masks > 1) return "duplicate layer mask record";
    if (mask) {
        vmax_rec m = *mask;
        size_t size;
        if (m.n > 1024 * (count + 1)) return "layer mask record larger than its snapshots need";
        if (!m.p && (error = vmax_decompress(c, m.stored, m.stored_n, m.n, m.codec, &m.p, &size))) return error;
        if ((error = vmax_read_masks(c, &m, m.type == VMAX_4CC("MASK"), o->snapshots, count))) return error;
    }
    runs = (vmax_rec *)malloc((n_runs ? n_runs : 1) * sizeof *runs);
    ends = (size_t *)malloc((n_runs ? n_runs : 1) * sizeof *ends);
    blobs = (vmax_blob *)malloc((count ? count : 1) * sizeof *blobs);
    if (!runs || !ends || !blobs) error = "out of memory";
    for (i = 0, n_runs = 0; i < recs->n && !error; ++i) {
        if (recs->r[i].type != VMAX_4CC("SDAT")) continue;
        runs[n_runs] = recs->r[i];
        total += recs->r[i].n;
        ends[n_runs++] = total;
    }
    for (i = 0; i < count && !error; ++i) {
        const uint8_t *d = sidx->p + 4 + 26 * i;
        vmax_snapshot *s = &o->snapshots[i];
        unsigned chunk = vmax_le16(d + 4), mode = d[7], first = vmax_le16(d + 8), n = vmax_le16(d + 10),
                 occupied = vmax_le16(d + 12);
        size_t offset = vmax_le32(d + 14), length = vmax_le32(d + 18);
        uint32_t crc = vmax_le32(d + 22);
        vmax_blob *b = NULL;
        s->session = (int32_t)vmax_le32(d);
        s->chunk = chunk;
        s->type = d[6];
        s->first = first;
        if (chunk >= 4096 || mode > 5 || occupied > n || first + n > VMAX_CHUNK_VOXELS) {
            error = "malformed snapshot descriptor";
            break;
        }
        if (mode == 0 || mode == 3) {
            if (n || (mode == 0 && first) || offset || length || crc) error = "malformed snapshot descriptor";
            s->voxels = mode ? VMAX_VOXELS_EMPTY : VMAX_VOXELS_ABSENT;
            continue;
        }
        if (!n) {
            error = "malformed snapshot descriptor";
            break;
        }
        if ((mode != 2) != (occupied == n) || !length || (mode == 4 && length != 2 * (size_t)n)) {
            error = "malformed snapshot occupancy count";
            break;
        }
        {
            size_t lo = 0, hi = n_blobs;
            while (lo < hi) {
                size_t mid = lo + (hi - lo) / 2;
                if (blobs[mid].offset < offset) lo = mid + 1;
                else hi = mid;
            }
            if (lo < n_blobs && blobs[lo].offset == offset) b = &blobs[lo];
        }
        if (b) {
            if (b->count != n || b->occupied != occupied || b->length != length || b->crc != crc || b->mode != mode) {
                error = "inconsistent snapshot reference";
                break;
            }
        } else {
            size_t lo = 0, hi = n_runs;
            if (offset != next) {
                error = "overlapping or missing snapshot payload";
                break;
            }
            while (lo < hi) {
                size_t mid = lo + (hi - lo) / 2;
                if (ends[mid] <= offset) lo = mid + 1;
                else hi = mid;
            }
            if (lo == n_runs || length > ends[lo] - offset) {
                error = "snapshot entry outside its SDAT record";
                break;
            }
            b = &blobs[n_blobs++];
            b->offset = offset;
            b->length = length;
            b->block = lo;
            b->start = offset - (ends[lo] - runs[lo].n);
            b->count = n;
            b->occupied = occupied;
            b->crc = crc;
            b->mode = mode;
            b->bytes = NULL;
            next += length;
        }
        s->voxels = VMAX_VOXELS_SPAN;
        s->count = n;
        s->bytes = (const uint8_t *)b;
    }
    if (!error && next != total) error = "unreferenced snapshot payload";
    {
        vmax_buf held = {0, 0, 0};
        size_t block = n_runs, size;
        const vmax_blob *prev = NULL;
        for (i = 0; i < n_blobs && !error; ++i) {
            vmax_rec *run = &runs[blobs[i].block];
            vmax_blob *b = &blobs[i];
            if (b->block != block) {
                free(held.p);
                memset(&held, 0, sizeof held);
                block = b->block;
                prev = NULL;
                if (!run->p)
                    error = vmax_decode_record(c, run->stored, run->stored_n, run->n, run->codec, &run->p, &size, &held);
            }
            if (error) break;
            if (prev && prev->mode == b->mode && prev->count == b->count && prev->occupied == b->occupied &&
                prev->crc == b->crc && prev->length == b->length && !memcmp(run->p + prev->start, run->p + b->start, b->length)) {
                if (b->mode != 4) error = vmax_spend(c, b->count, 2);
                b->bytes = prev->bytes;
                continue;
            }
            error = vmax_expand(c, run, b, held.p != NULL);
            prev = b;
        }
        free(held.p);
    }
    for (i = 0; i < count && !error; ++i)
        if (o->snapshots[i].voxels == VMAX_VOXELS_SPAN)
            o->snapshots[i].bytes = ((const vmax_blob *)o->snapshots[i].bytes)->bytes;
    free(runs);
    free(ends);
    free(blobs);
    return error;
}

/* Original encoding (SPEC §9) */

static int vmax_all(const vmax_value *array, int type) {
    size_t i;
    if (!vmax_is(array, VMAX_ARRAY)) return 0;
    for (i = 0; i < array->n; ++i)
        if (array->items[i].type != type && !(type == VMAX_INT && vmax_is_number(&array->items[i]))) return 0;
    return 1;
}

/* (v as? NSNumber)?.intValue */
static int vmax_number_int(const vmax_value *v, int64_t *out) { return vmax_is_number(v) && vmax_int_value(v, out); }

static int64_t vmax_number_or(const vmax_value *v, int64_t fallback) {
    int64_t out;
    return vmax_number_int(v, &out) ? out : fallback;
}

static int vmax_w(const vmax_value *st, const char *key, int64_t *out) {
    const vmax_value *a = vmax_dict_get(st, key);
    if (!vmax_all(a, VMAX_INT) || a->n != 4) return 0;
    return vmax_int_value(&a->items[3], out);
}

static const char *vmax_stats_int(const vmax_value *v, int64_t *out) {
    return vmax_is_number(v) && vmax_exact_int(v, out) ? NULL : "invalid snapshot statistic integer";
}

static const char *vmax_stats_ints(const vmax_value *v, size_t n, int64_t *out) {
    size_t i;
    const char *error;
    if (!vmax_all(v, VMAX_INT) || v->n != n) return "invalid snapshot statistic vector";
    for (i = 0; i < n; ++i)
        if ((error = vmax_stats_int(&v->items[i], &out[i]))) return error;
    return NULL;
}

/* SnapshotStats(plist:) */
static const char *vmax_plist_stats(const vmax_value *st, vmax_stats *s) {
    const vmax_value *extent = vmax_dict_get(st, "extent"), *v;
    const char *error;
    memset(s, 0, sizeof *s);
    if ((error = vmax_stats_int(vmax_dict_get(st, "count"), &s->count)) ||
        (error = vmax_stats_int(vmax_dict_get(st, "scount"), &s->selected_count)) ||
        (error = vmax_stats_ints(vmax_dict_get(st, "min"), 4, s->min)) ||
        (error = vmax_stats_ints(vmax_dict_get(st, "max"), 4, s->max)) ||
        (error = vmax_stats_ints(vmax_dict_get(st, "smin"), 4, s->selected_min)) ||
        (error = vmax_stats_ints(vmax_dict_get(st, "smax"), 4, s->selected_max)))
        return error;
    memcpy(s->extent_min, s->min, sizeof s->min);
    memcpy(s->extent_max, s->max, sizeof s->max);
    if ((v = vmax_dict_get(st, "emin")) && (error = vmax_stats_ints(v, 4, s->extent_min))) return error;
    if ((v = vmax_dict_get(st, "emax")) && (error = vmax_stats_ints(v, 4, s->extent_max))) return error;
    if (!vmax_is(extent, VMAX_DICT)) return "invalid snapshot extent";
    if ((error = vmax_stats_int(vmax_dict_get(extent, "o"), &s->extent_order))) return error;
    if ((v = vmax_dict_get(extent, "r"))) {
        const vmax_value *f = vmax_dict_get(v, "f");
        if (!vmax_is(v, VMAX_DICT) || (f && !vmax_bool_value(f, &s->flat))) return "invalid snapshot region";
        if ((error = vmax_stats_ints(vmax_dict_get(v, "min"), 3, s->region_min)) ||
            (error = vmax_stats_ints(vmax_dict_get(v, "max"), 3, s->region_max)))
            return error;
        s->has_region = 1;
    }
    if ((v = vmax_dict_get(st, "psum"))) {
        if ((error = vmax_stats_ints(v, 3, s->position_sum))) return error;
        s->has_position_sum = 1;
    }
    if ((v = vmax_dict_get(st, "ecnt"))) {
        if ((error = vmax_stats_int(v, &s->extent_count))) return error;
        s->has_extent_count = 1;
    }
    if ((v = vmax_dict_get(st, "spsum"))) {
        if ((error = vmax_stats_ints(v, 3, s->selected_position_sum))) return error;
        s->has_selected_position_sum = 1;
    }
    return NULL;
}

static vmax_value *vmax_node(vmax_arena *a, int type) {
    vmax_value *v = (vmax_value *)vmax_alloc(a, sizeof *v);
    if (v) {
        memset(v, 0, sizeof *v);
        v->type = type;
    }
    return v;
}

static void vmax_set_int(vmax_value *v, int64_t i) {
    memset(v, 0, sizeof *v);
    v->type = i < 0 ? VMAX_NEGATIVE : VMAX_UNSIGNED;
    v->u = i < 0 ? (uint64_t)(-1 - i) : (uint64_t)i;
}

static void vmax_set_text(vmax_value *v, const char *s) {
    memset(v, 0, sizeof *v);
    v->type = VMAX_STRING;
    v->s = (const uint8_t *)s;
    v->n = strlen(s);
}

static vmax_value *vmax_int_array(vmax_arena *a, const int64_t *values, size_t n) {
    vmax_value *v = vmax_node(a, VMAX_ARRAY);
    size_t i;
    if (!v || !(v->items = (vmax_value *)vmax_alloc_array(a, n, sizeof(vmax_value)))) return NULL;
    v->n = n;
    for (i = 0; i < n; ++i) vmax_set_int(&v->items[i], values[i]);
    return v;
}

typedef struct { vmax_value *map; size_t cap; vmax_arena *a; } vmax_map_builder;

static int vmax_map_begin(vmax_map_builder *m, vmax_arena *a, size_t cap) {
    m->a = a;
    m->cap = cap;
    if (!(m->map = vmax_node(a, VMAX_DICT))) return 0;
    return (m->map->items = (vmax_value *)vmax_alloc_array(a, 2 * cap, sizeof(vmax_value))) != NULL;
}

static vmax_value *vmax_map_add(vmax_map_builder *m, const char *key) {
    vmax_value *slot = &m->map->items[2 * m->map->n];
    vmax_set_text(slot, key);
    ++m->map->n;
    return slot + 1;
}

static int vmax_map_put(vmax_map_builder *m, const char *key, const vmax_value *v) {
    if (!v) return 0;
    *vmax_map_add(m, key) = *v;
    return 1;
}

static vmax_value *vmax_data_node(vmax_arena *a, const uint8_t *p, size_t n) {
    vmax_value *v = vmax_node(a, VMAX_DATA);
    if (v) {
        v->s = p;
        v->n = n;
    }
    return v;
}

static int vmax_vec_ne(const int64_t *a, const int64_t *b) { return memcmp(a, b, 4 * sizeof *a) != 0; }

/* SnapshotStats.plist and SnapshotFileFields.generated as CBOR */
static vmax_value *vmax_generated(vmax_arena *a, const vmax_snapshot *s) {
    vmax_map_builder st, extent, region, id, storage, root;
    const vmax_stats *t = &s->stats;
    if (!vmax_map_begin(&extent, a, 2) || !vmax_map_begin(&st, a, 12) || !vmax_map_begin(&id, a, 3) ||
        !vmax_map_begin(&storage, a, 5) || !vmax_map_begin(&root, a, 1))
        return NULL;
    vmax_set_int(vmax_map_add(&extent, "o"), t->extent_order);
    if (t->has_region) {
        if (!vmax_map_begin(&region, a, 3) || !vmax_map_put(&region, "min", vmax_int_array(a, t->region_min, 3)) ||
            !vmax_map_put(&region, "max", vmax_int_array(a, t->region_max, 3)))
            return NULL;
        if (t->flat) {
            vmax_value *f = vmax_map_add(&region, "f");
            f->type = VMAX_BOOL;
            f->u = 1;
        }
        *vmax_map_add(&extent, "r") = *region.map;
    }
    vmax_set_int(vmax_map_add(&st, "count"), t->count);
    vmax_set_int(vmax_map_add(&st, "scount"), t->selected_count);
    if (!vmax_map_put(&st, "min", vmax_int_array(a, t->min, 4)) || !vmax_map_put(&st, "max", vmax_int_array(a, t->max, 4)) ||
        !vmax_map_put(&st, "smin", vmax_int_array(a, t->selected_min, 4)) ||
        !vmax_map_put(&st, "smax", vmax_int_array(a, t->selected_max, 4)))
        return NULL;
    *vmax_map_add(&st, "extent") = *extent.map;
    if (vmax_vec_ne(t->extent_min, t->min) && !vmax_map_put(&st, "emin", vmax_int_array(a, t->extent_min, 4))) return NULL;
    if (vmax_vec_ne(t->extent_max, t->max) && !vmax_map_put(&st, "emax", vmax_int_array(a, t->extent_max, 4))) return NULL;
    if (t->has_position_sum && !vmax_map_put(&st, "psum", vmax_int_array(a, t->position_sum, 3))) return NULL;
    if (t->has_extent_count) vmax_set_int(vmax_map_add(&st, "ecnt"), t->extent_count);
    if (t->has_selected_position_sum && !vmax_map_put(&st, "spsum", vmax_int_array(a, t->selected_position_sum, 3)))
        return NULL;
    vmax_set_int(vmax_map_add(&id, "s"), s->session);
    vmax_set_int(vmax_map_add(&id, "c"), s->chunk);
    vmax_set_int(vmax_map_add(&id, "t"), s->type);
    *vmax_map_add(&storage, "id") = *id.map;
    *vmax_map_add(&storage, "st") = *st.map;
    if (s->voxels != VMAX_VOXELS_ABSENT &&
        !vmax_map_put(&storage, "ds", vmax_data_node(a, s->bytes, s->voxels == VMAX_VOXELS_SPAN ? 2 * (size_t)s->count : 0)))
        return NULL;
    if (s->mask[0] && !vmax_map_put(&storage, "lc", vmax_data_node(a, s->mask_bytes[0], s->mask[0] == VMAX_MASK_PRESENT ? 256 : 0)))
        return NULL;
    if (s->mask[1] && !vmax_map_put(&storage, "dlc", vmax_data_node(a, s->mask_bytes[1], s->mask[1] == VMAX_MASK_PRESENT ? 256 : 0)))
        return NULL;
    *vmax_map_add(&root, "s") = *storage.map;
    return root.map;
}

/* CBOR.from(plist:) */
static const char *vmax_plist_cbor(vmax_arena *a, const vmax_value *p, vmax_value *out, int depth) {
    size_t i;
    const char *error;
    memset(out, 0, sizeof *out);
    if (depth > VMAX_MAX_DEPTH) return "property list nested too deeply";
    switch (p->type) {
    case VMAX_BOOL:
    case VMAX_NULL:
    case VMAX_STRING:
    case VMAX_DATA:
        *out = *p;
        return NULL;
    case VMAX_REAL:
        out->type = VMAX_REAL;
        out->width = 8;
        out->d = p->d;
        return NULL;
    case VMAX_INT:
        vmax_set_int(out, (int64_t)p->u);
        return NULL;
    case VMAX_DATE:
        out->type = VMAX_TAG;
        out->u = 1;
        if (!(out->items = vmax_node(a, VMAX_REAL))) return "out of memory";
        out->items->width = 8;
        out->items->d = p->d + 978307200.0;
        return NULL;
    case VMAX_ARRAY:
    case VMAX_DICT:
        *out = *p;
        if (!p->n) return NULL;
        if (!(out->items = (vmax_value *)vmax_alloc_array(a, p->type == VMAX_DICT ? 2 * p->n : p->n, sizeof(vmax_value))))
            return "out of memory";
        for (i = 0; i < (p->type == VMAX_DICT ? 2 * p->n : p->n); ++i)
            if ((error = vmax_plist_cbor(a, &p->items[i], &out->items[i], depth + 1))) return error;
        return NULL;
    default:
        return "unsupported value in a snapshot entry";
    }
}

static const vmax_value *vmax_map_find(const vmax_value *map, const vmax_value *key, int *oom) {
    size_t i;
    for (i = 0; i < map->n; ++i) {
        int same = vmax_same(&map->items[2 * i], key);
        if (same < 0) *oom = 1;
        if (same > 0) return &map->items[2 * i + 1];
    }
    return NULL;
}

/* SnapshotFileFields.changes: NULL result with *changed 0 means equal. */
static const char *vmax_changes(vmax_arena *a, const vmax_value *base, const vmax_value *value, vmax_value *out,
                                int *changed) {
    size_t i, n = 0;
    int same = vmax_same(base, value), oom = 0;
    if (same < 0) return "out of memory";
    *changed = !same;
    if (same) return NULL;
    if (base->type != VMAX_DICT || value->type != VMAX_DICT) {
        *out = *value;
        return NULL;
    }
    *out = *value;
    out->items = (vmax_value *)vmax_alloc_array(a, 2 * (value->n + base->n) + 2, sizeof(vmax_value));
    if (!out->items) return "out of memory";
    for (i = 0; i < value->n; ++i) {
        const vmax_value *key = &value->items[2 * i], *before = vmax_map_find(base, key, &oom);
        int sub = 1;
        const char *error;
        if (oom) return "out of memory";
        out->items[2 * n] = *key;
        if (!before) out->items[2 * n + 1] = value->items[2 * i + 1];
        else if ((error = vmax_changes(a, before, &value->items[2 * i + 1], &out->items[2 * n + 1], &sub))) return error;
        if (sub) ++n;
    }
    for (i = 0; i < base->n; ++i) {
        if (vmax_map_find(value, &base->items[2 * i], &oom)) continue;
        if (oom) return "out of memory";
        out->items[2 * n] = base->items[2 * i];
        memset(&out->items[2 * n + 1], 0, sizeof(vmax_value));
        out->items[2 * n + 1].type = VMAX_NULL;
        ++n;
    }
    out->n = n;
    return NULL;
}

/* SnapshotFileFields.read */
/* fields_only: check and read the typed fields, without the extension map. */
/* temp holds the values used only to find the extension fields; the caller resets it. */
static const char *vmax_v1_entry(vmax_ctx *c, vmax_arena *temp, const vmax_value *entry, vmax_snapshot *out,
                                 int fields_only) {
    const vmax_value *s = vmax_dict_get(entry, "s"), *id, *st, *ds;
    int64_t count, selected, mn, mx, emn, emx, smn = 0, smx = -1, expected;
    int valid = 0;
    unsigned k;
    const char *error;
    vmax_value *base, stored, diff;
    vmax_buf extras = {0, 0, 0};
    memset(out, 0, sizeof *out);
    if (!vmax_is(s, VMAX_DICT)) return "malformed history snapshot";
    id = vmax_dict_get(s, "id");
    st = vmax_dict_get(s, "st");
    if (!vmax_is(id, VMAX_DICT) || !vmax_is(st, VMAX_DICT)) return "malformed snapshot entry";
    out->chunk = vmax_number_or(vmax_dict_get(id, "c"), -1);
    if (out->chunk < 0 || out->chunk >= 4096) return "snapshot chunk out of range";
    out->session = vmax_number_or(vmax_dict_get(id, "s"), 0);
    out->type = vmax_number_or(vmax_dict_get(id, "t"), 0);
    count = vmax_number_or(vmax_dict_get(st, "count"), 0);
    selected = vmax_number_or(vmax_dict_get(st, "scount"), 0);
    if (count >= 0 && selected >= 0) {
        if (!count) valid = 1;
        else if (vmax_w(st, "min", &mn) && vmax_w(st, "max", &mx) && mn >= 0 && mx >= mn && mx < VMAX_CHUNK_VOXELS) {
            if (!vmax_w(st, "emin", &emn)) emn = mn;
            if (!vmax_w(st, "emax", &emx)) emx = mx;
            if (!(emx >= emn && (emn < 0 || emx >= VMAX_CHUNK_VOXELS)) &&
                (selected <= 0 || (vmax_w(st, "smin", &smn) && vmax_w(st, "smax", &smx) && smn >= 0 && smx >= smn &&
                                   smx < VMAX_CHUNK_VOXELS))) {
                int selection = out->type == 5;
                size_t bytes;
                if (selected <= 0) {
                    smn = 0;
                    smx = -1;
                }
                expected = selection ? (selected > 0 ? smx - smn + 1 : 0) : mx - mn + 1;
                ds = vmax_dict_get(s, "ds");
                bytes = vmax_is(ds, VMAX_DATA) ? ds->n : 0;
                if (bytes % 2 == 0 && (int64_t)(bytes / 2) == expected) {
                    valid = 1;
                    if (expected > 0) {
                        out->voxels = VMAX_VOXELS_SPAN;
                        out->first = (uint32_t)(selection ? smn : mn);
                        out->count = (uint32_t)expected;
                        out->bytes = ds->s;
                    }
                }
            }
        }
    }
    for (k = 0; k < 2; ++k) {
        const vmax_value *m = vmax_dict_get(s, k ? "dlc" : "lc");
        if (!m) continue;
        if (m->type != VMAX_DATA) return "snapshot mask is not data";
        if (m->n && m->n != 256) return "invalid snapshot layer mask length";
        out->mask[k] = m->n ? VMAX_MASK_PRESENT : VMAX_MASK_EMPTY;
        out->mask_bytes[k] = m->n ? m->s : NULL;
    }
    if ((error = vmax_plist_stats(st, &out->stats))) return error;
    if (!valid) return "invalid file snapshot";
    if (fields_only) return NULL;
    if (!(base = vmax_generated(temp, out))) return "out of memory";
    if ((error = vmax_plist_cbor(temp, entry, &stored, 0)) || (error = vmax_changes(temp, base, &stored, &diff, &valid)))
        return error;
    if (!valid) return NULL;
    if (!vmax_cbor_encode(&diff, &extras, 0)) {
        free(extras.p);
        return "out of memory";
    }
    return vmax_keep(c, &extras, &out->extras, &out->extras_size);
}

static const char *vmax_v1_plist(vmax_ctx *c, const uint8_t *d, size_t n, vmax_value **root, const uint8_t **plist,
                                 size_t *plist_n) {
    const uint8_t *p = d;
    size_t size = n;
    const char *error;
    if (n < 8 || memcmp(d, "bplist00", 8)) {
        if ((error = vmax_inflate_lzfse(c, d, n, (size_t)c->file, 0, &p, &size)) == vmax_over_limit && c->history)
            return vmax_history_over;
        if (error || size < 8 || memcmp(p, "bplist00", 8)) return "expected a binary property list";
        c->inflated += size;
    }
    if ((error = vmax_bplist_parse(p, size, c->a, root))) return error;
    *plist = p;
    *plist_n = size;
    return NULL;
}

static int vmax_has_uid(const vmax_value *v) {
    size_t i;
    if (v->type == VMAX_UID || v->type == VMAX_NULL) return 1;
    if (v->type == VMAX_ARRAY)
        for (i = 0; i < v->n; ++i)
            if (vmax_has_uid(&v->items[i])) return 1;
    if (v->type == VMAX_DICT)
        for (i = 0; i < v->n; ++i)
            if (vmax_has_uid(&v->items[2 * i + 1])) return 1;
    return 0;
}

/* PropertyListEncoder writes equal numbers once. Walking dictionaries in sorted key order, keys before values, every
 * zero real takes the sign of the first zero of its width (dates apart). NaN never merges. */
static const char *vmax_reencode(vmax_arena *a, const vmax_value *in, vmax_value *out, int zero[3]) {
    size_t i, n = in->type == VMAX_DICT ? 2 * in->n : in->n;
    vmax_key_ref *refs;
    *out = *in;
    if ((in->type == VMAX_REAL || in->type == VMAX_DATE) && in->d == 0) {
        int k = in->type == VMAX_DATE ? 2 : in->width == 4;
        uint64_t bits;
        memcpy(&bits, &in->d, 8);
        if (zero[k] < 0) zero[k] = (int)(bits >> 63);
        else out->d = zero[k] ? -0.0 : 0.0;
    }
    if ((in->type != VMAX_ARRAY && in->type != VMAX_DICT) || !n) return NULL;
    if (!(out->items = (vmax_value *)vmax_alloc_array(a, n, sizeof(vmax_value)))) return "out of memory";
    if (in->type == VMAX_ARRAY) {
        for (i = 0; i < n; ++i)
            if (vmax_reencode(a, &in->items[i], &out->items[i], zero)) return "out of memory";
        return NULL;
    }
    memcpy(out->items, in->items, n * sizeof(vmax_value));
    if (!(refs = (vmax_key_ref *)malloc(in->n * sizeof *refs))) return "out of memory";
    for (i = 0; i < in->n; ++i) {
        refs[i].s = in->items[2 * i].s;
        refs[i].n = in->items[2 * i].n;
        refs[i].index = i;
    }
    qsort(refs, in->n, sizeof *refs, vmax_key_cmp);
    for (i = 0; i < in->n; ++i)
        if (vmax_reencode(a, &in->items[2 * refs[i].index + 1], &out->items[2 * refs[i].index + 1], zero)) break;
    free(refs);
    return i < in->n ? "out of memory" : NULL;
}

static int64_t vmax_version(const vmax_value *root) { return vmax_number_or(vmax_dict_get(root, "v"), 0); }

static const char *vmax_v1(vmax_ctx *c, const uint8_t *d, size_t n, unsigned kind, vmax_object *o) {
    vmax_value *root;
    const vmax_value *list;
    const char *error;
    vmax_arena temp = {NULL, NULL};
    size_t i;
    if ((error = vmax_v1_plist(c, d, n, &root, &o->metadata_bytes, &o->metadata_size))) return error;
    if (kind == VMAX_CONTENTS) {
        if (root->type != VMAX_DICT) return "malformed object contents";
        o->metadata = root;
        if (vmax_version(root) < 4) {
            if (!vmax_is(vmax_dict_get(root, "chunks"), VMAX_DATA) || !vmax_all(vmax_dict_get(root, "voxels"), VMAX_DATA))
                return "malformed legacy voxel arrays";
            return NULL;
        }
        list = vmax_dict_get(root, "snapshots");
        if (!vmax_all(list, VMAX_DICT)) return "malformed object snapshots";
        if (list->n) {
            vmax_value bare = *root, *copy = vmax_node(c->a, VMAX_DICT);
            int zero[3] = {-1, -1, -1};
            if (vmax_has_uid(root)) return "unsupported property list value";
            if (!copy || !(bare.items = (vmax_value *)vmax_alloc_array(c->a, 2 * root->n, sizeof(vmax_value))))
                return "out of memory";
            memcpy(bare.items, root->items, 2 * root->n * sizeof(vmax_value));
            for (i = 0; i < root->n; ++i)
                if (vmax_is_key(&bare.items[2 * i], "snapshots")) {
                    memset(&bare.items[2 * i + 1], 0, sizeof(vmax_value));
                    bare.items[2 * i + 1].type = VMAX_ARRAY;
                }
            if ((error = vmax_reencode(c->a, &bare, copy, zero))) return error;
            o->metadata = copy;
            o->metadata_bytes = NULL;
            o->metadata_size = 0;
        }
    } else {
        o->metadata_bytes = NULL;
        o->metadata_size = 0;
        list = root;
        if (!vmax_all(list, VMAX_DICT)) return "malformed snapshot list";
    }
    if (!list->n) return NULL;
    if (!(o->snapshots = (vmax_snapshot *)vmax_alloc_array(c->a, list->n, sizeof(vmax_snapshot)))) return "out of memory";
    o->snapshot_count = list->n;
    for (i = 0, error = NULL; i < list->n && !error; ++i) {
        error = vmax_v1_entry(c, &temp, &list->items[i], &o->snapshots[i], 0);
        vmax_arena_reset(&temp);
    }
    vmax_arena_free(&temp);
    return error;
}

/* Object API */

/* owned, when not NULL, is data from malloc: the object keeps it instead of a copy, and it is freed on every error.
 * borrow: the object reads data in place, so data must outlive it. */
static const char *vmax_object_load(const uint8_t *data, size_t size, unsigned kind, vmax_object *out, uint64_t room,
                                    size_t max_decoded, uint64_t *inflated, uint8_t *owned, uint8_t *scratch,
                                    int borrow) {
    vmax_ctx c;
    vmax_recs recs = {0, 0, 0};
    const uint8_t *copy = owned;
    const char *error = NULL;
    memset(out, 0, sizeof *out);
    *inflated = 0;
    if (kind != VMAX_CONTENTS && kind != VMAX_HISTORY) {
        free(owned);
        return "unknown object kind";
    }
    out->kind = kind;
    if (!(c.a = vmax_arena_new())) {
        free(owned);
        return "out of memory";
    }
    c.history = kind == VMAX_HISTORY;
    c.file = c.history ? max_decoded : VMAX_LIMIT;
    c.budget = c.history && max_decoded > VMAX_BUDGET ? max_decoded : VMAX_BUDGET;
    c.inflated = 0;
    c.room = room;
    c.scratch = scratch;
    out->owner = c.a;
    if (borrow) copy = data;
    else if (owned && size) {
        if (!vmax_adopt(c.a, owned)) error = "out of memory";
    } else {
        uint8_t *p = (uint8_t *)vmax_alloc(c.a, size);
        free(owned);
        if (!p) error = "out of memory";
        else if (size) memcpy(p, data, size);
        copy = p;
    }
    if (error) {
    } else if (size >= 4 && !memcmp(copy, "VXC\032", 4)) {
        if (size >= 5 && (copy[4] >> 6) >= 2) error = vmax_compact(&c, copy, size, kind, &recs);
        else error = vmax_fixed(&c, copy, size, kind, &recs);
        if (!error && kind == VMAX_CONTENTS) {
            const vmax_rec *meta = NULL;
            size_t i, metas = 0;
            for (i = 0; i < recs.n; ++i)
                if (recs.r[i].type == VMAX_4CC("META")) meta = &recs.r[i], ++metas;
            if (metas != 1 || meta->n < 8 || memcmp(meta->p, "bplist00", 8)) error = "malformed object metadata";
            else if (!(error = vmax_bplist_parse(meta->p, meta->n, c.a, (vmax_value **)&out->metadata)) &&
                     out->metadata->type != VMAX_DICT)
                error = "object metadata is not a dictionary";
            else {
                out->metadata_bytes = meta->p;
                out->metadata_size = meta->n;
            }
        }
        if (!error) error = vmax_runs(&c, &recs, out);
    } else error = vmax_v1(&c, copy, size, kind, out);
    free(recs.r);
    if (!error && kind == VMAX_CONTENTS) out->legacy = vmax_version(out->metadata) < 4;
    if (error) vmax_object_free(out);
    *inflated = c.inflated;
    return error;
}

const char *vmax_object_read(const uint8_t *data, size_t size, unsigned kind, vmax_object *out) {
    return vmax_object_read_max(data, size, kind, VMAX_LIMIT, out);
}

const char *vmax_object_read_owned(uint8_t *data, size_t size, unsigned kind, vmax_object *out) {
    return vmax_object_read_owned_max(data, size, kind, VMAX_LIMIT, out);
}

const char *vmax_object_read_max(const uint8_t *data, size_t size, unsigned kind, size_t max_decoded, vmax_object *out) {
    uint64_t inflated;
    return vmax_object_load(data, size, kind, out, UINT64_MAX, max_decoded, &inflated, NULL, NULL, 0);
}

const char *vmax_object_read_owned_max(uint8_t *data, size_t size, unsigned kind, size_t max_decoded,
                                       vmax_object *out) {
    uint64_t inflated;
    return vmax_object_load(data, size, kind, out, UINT64_MAX, max_decoded, &inflated, data, NULL, 0);
}

void vmax_object_free(vmax_object *object) {
    if (!object) return;
    vmax_owner_free(object->owner);
    memset(object, 0, sizeof *object);
}

/* Geometry */

typedef struct { int64_t x, y, z; uint8_t layer, colour; } vmax_cell;

static int vmax_cell_cmp(const void *a, const void *b) {
    const vmax_cell *p = (const vmax_cell *)a, *q = (const vmax_cell *)b;
    if (p->x != q->x) return p->x < q->x ? -1 : 1;
    if (p->y != q->y) return p->y < q->y ? -1 : 1;
    if (p->z != q->z) return p->z < q->z ? -1 : 1;
    if (p->layer != q->layer) return p->layer < q->layer ? -1 : 1;
    return (p->colour > q->colour) - (p->colour < q->colour);
}

static int64_t vmax_unmorton(uint64_t index, unsigned bits, unsigned axis) {
    int64_t p = 0;
    unsigned bit;
    for (bit = 0; bit < bits; ++bit) p |= (int64_t)((index >> (3 * bit + axis)) & 1) << bit;
    return p;
}

typedef struct { int64_t key; size_t index; } vmax_chunk_ref;

static int vmax_chunk_cmp(const void *a, const void *b) {
    const vmax_chunk_ref *p = (const vmax_chunk_ref *)a, *q = (const vmax_chunk_ref *)b;
    if (p->key != q->key) return p->key < q->key ? -1 : 1;
    return (p->index > q->index) - (p->index < q->index);
}

typedef struct { vmax_cell *cells; size_t n, cap; } vmax_cells;

static int vmax_add_cell(vmax_cells *l, int64_t x, int64_t y, int64_t z, uint8_t layer, uint8_t colour) {
    if (l->n == l->cap) {
        size_t cap = l->cap ? 2 * l->cap : 4096;
        vmax_cell *cells;
        if (cap > VMAX_BUDGET / sizeof *cells) return 0;
        cells = (vmax_cell *)realloc(l->cells, cap * sizeof *cells);
        if (!cells) return 0;
        l->cells = cells;
        l->cap = cap;
    }
    l->cells[l->n].x = x;
    l->cells[l->n].y = y;
    l->cells[l->n].z = z;
    l->cells[l->n].layer = layer;
    l->cells[l->n].colour = colour;
    ++l->n;
    return 1;
}

static const char *vmax_legacy_voxels(const vmax_value *root, int (*each)(void *, const vmax_voxel *), void *context) {
    const vmax_value *chunks = vmax_dict_get(root, "chunks"), *arrays = vmax_dict_get(root, "voxels");
    int64_t version = vmax_version(root);
    vmax_cells cells = {0, 0, 0};
    const char *error = NULL;
    size_t i, local;
    if (!vmax_is(chunks, VMAX_DATA) || !vmax_all(arrays, VMAX_DATA) || chunks->n / 16 != arrays->n || chunks->n % 16)
        return "malformed legacy voxel arrays";
    for (i = 0; i < arrays->n && !error; ++i) {
        const uint8_t *h = chunks->s + 16 * i;
        const vmax_value *data = &arrays->items[i];
        size_t stride = version >= 1 && (int32_t)vmax_le32(h + 12) == 1 ? 2 : 1;
        if (data->n % stride || data->n / stride > VMAX_CHUNK_VOXELS) error = "malformed legacy chunk size";
        for (local = 0; !error && local < data->n / stride; ++local) {
            uint8_t colour = data->s[local * stride + stride - 1];
            if (colour && !vmax_add_cell(&cells, (int64_t)(int32_t)vmax_le32(h) + vmax_unmorton(local, 5, 0),
                                         (int64_t)(int32_t)vmax_le32(h + 4) + vmax_unmorton(local, 5, 1),
                                         (int64_t)(int32_t)vmax_le32(h + 8) + vmax_unmorton(local, 5, 2),
                                         stride == 2 ? data->s[local * 2] : 0, colour))
                error = "too many voxels for the reader's budget";
        }
    }
    if (!error && cells.n) qsort(cells.cells, cells.n, sizeof *cells.cells, vmax_cell_cmp);
    for (i = 0; i < cells.n && !error; ++i) {
        vmax_voxel v;
        v.x = cells.cells[i].x;
        v.y = cells.cells[i].y;
        v.z = cells.cells[i].z;
        v.layer = cells.cells[i].layer;
        v.colour = cells.cells[i].colour;
        if (each(context, &v)) error = "voxel visit stopped";
    }
    free(cells.cells);
    return error;
}

/* The last snapshot of each chunk in x, y, z order: the chunks that share an x
 * origin one x plane at a time, and within a plane the chunks that share a y
 * origin row by row, so no voxel is sorted or stored. */
static const char *vmax_snapshot_voxels(const vmax_object *o, int (*each)(void *, const vmax_voxel *), void *context) {
    vmax_chunk_ref *refs;
    size_t i, n = 0, group, end, row, rend, g, spread[32];
    const char *error = NULL;
    if (!o->snapshot_count) return NULL;
    if (!(refs = (vmax_chunk_ref *)malloc(o->snapshot_count * sizeof *refs))) return "out of memory";
    for (i = 0; i < o->snapshot_count; ++i) {
        refs[i].key = o->snapshots[i].chunk;
        refs[i].index = i;
    }
    qsort(refs, o->snapshot_count, sizeof *refs, vmax_chunk_cmp);
    for (i = 0; i < o->snapshot_count; ++i) {
        const vmax_snapshot *s = &o->snapshots[refs[i].index];
        uint64_t chunk = (uint64_t)s->chunk;
        if ((i + 1 < o->snapshot_count && refs[i + 1].key == refs[i].key) || s->voxels != VMAX_VOXELS_SPAN) continue;
        refs[n].key = vmax_unmorton(chunk, 4, 0) << 8 | vmax_unmorton(chunk, 4, 1) << 4 | vmax_unmorton(chunk, 4, 2);
        refs[n++].index = refs[i].index;
    }
    qsort(refs, n, sizeof *refs, vmax_chunk_cmp);
    for (i = 0; i < 32; ++i) {
        unsigned bit;
        spread[i] = 0;
        for (bit = 0; bit < 5; ++bit) spread[i] |= (size_t)((i >> bit) & 1) << (3 * bit);
    }
    for (group = 0; group < n && !error; group = end) {
        unsigned x;
        for (end = group; end < n && refs[end].key >> 8 == refs[group].key >> 8; ++end) {
        }
        for (x = 0; x < 32 && !error; ++x)
            for (row = group; row < end && !error; row = rend) {
                unsigned y;
                for (rend = row; rend < end && refs[rend].key >> 4 == refs[row].key >> 4; ++rend) {
                }
                for (y = 0; y < 32 && !error; ++y)
                    for (g = row; g < rend && !error; ++g) {
                        const vmax_snapshot *s = &o->snapshots[refs[g].index];
                        unsigned z;
                        for (z = 0; z < 32; ++z) {
                            size_t local = spread[x] | spread[y] << 1 | spread[z] << 2, j;
                            vmax_voxel v;
                            if (local < s->first || local - s->first >= s->count) continue;
                            j = local - s->first;
                            if (!s->bytes[2 * j + 1]) continue;
                            v.x = 32 * (refs[g].key >> 8) + x;
                            v.y = 32 * (refs[g].key >> 4 & 15) + y;
                            v.z = 32 * (refs[g].key & 15) + z;
                            v.layer = s->bytes[2 * j];
                            v.colour = s->bytes[2 * j + 1];
                            if (each(context, &v)) {
                                error = "voxel visit stopped";
                                break;
                            }
                        }
                    }
            }
    }
    free(refs);
    return error;
}

const char *vmax_object_voxels(const vmax_object *o, int (*each)(void *context, const vmax_voxel *voxel), void *context) {
    if (o->kind != VMAX_CONTENTS) return "history files have no geometry";
    return o->legacy ? vmax_legacy_voxels(o->metadata, each, context) : vmax_snapshot_voxels(o, each, context);
}

/* Object summary (interop/vectors/README.md) */

typedef struct { vmax_sha256 sha; size_t count; } vmax_geometry_hash;

static char *vmax_put_decimal(char *p, int64_t value, char end) {
    char digits[20];
    uint64_t u = value < 0 ? 0 - (uint64_t)value : (uint64_t)value;
    size_t n = 0;
    if (value < 0) *p++ = '-';
    do digits[n++] = (char)('0' + u % 10);
    while (u /= 10);
    while (n) *p++ = digits[--n];
    *p++ = end;
    return p;
}

static int vmax_hash_voxel(void *context, const vmax_voxel *v) {
    vmax_geometry_hash *g = (vmax_geometry_hash *)context;
    char line[96], *p = line;
    p = vmax_put_decimal(p, v->x, ' ');
    p = vmax_put_decimal(p, v->y, ' ');
    p = vmax_put_decimal(p, v->z, ' ');
    p = vmax_put_decimal(p, v->layer, ' ');
    p = vmax_put_decimal(p, v->colour, '\n');
    vmax_sha256_add(&g->sha, line, (size_t)(p - line));
    ++g->count;
    return 0;
}

static int vmax_put_vector(vmax_buf *b, const int64_t *v, size_t n) {
    size_t i;
    for (i = 0; i < n; ++i)
        if (!vmax_printf(b, i ? ",%lld" : "%lld", (long long)v[i])) return 0;
    return 1;
}

static int vmax_put_v4(vmax_buf *b, const char *label, const int64_t *v) {
    int64_t xyzw[4];
    memcpy(xyzw, v, sizeof xyzw);
    return vmax_printf(b, " %s ", label) && vmax_put_vector(b, xyzw, 4);
}

static int vmax_put_mask(vmax_buf *b, const char *label, int state, const uint8_t *bytes) {
    char hex[65];
    if (state == VMAX_MASK_ABSENT) return vmax_printf(b, " %s absent", label);
    if (state == VMAX_MASK_EMPTY) return vmax_printf(b, " %s empty", label);
    vmax_sha256_of(bytes, 256, hex);
    return vmax_printf(b, " %s %s", label, hex);
}

static int vmax_span_cmp(const void *a, const void *b) {
    const vmax_snapshot *x = *(const vmax_snapshot *const *)a, *y = *(const vmax_snapshot *const *)b;
    uintptr_t p = (uintptr_t)x->bytes, q = (uintptr_t)y->bytes;
    if (p != q) return p < q ? -1 : 1;
    return x->count < y->count ? -1 : x->count > y->count;
}

/* The hash of each snapshot's voxel bytes, 65 characters apiece, computed once for snapshots sharing a payload. */
static char *vmax_span_hashes(const vmax_object *o) {
    size_t i, n = o->snapshot_count ? o->snapshot_count : 1;
    const vmax_snapshot **order = (const vmax_snapshot **)malloc(n * sizeof *order);
    char *hex = (char *)malloc(n * 65);
    if (!order || !hex) {
        free(order);
        free(hex);
        return NULL;
    }
    for (i = 0; i < o->snapshot_count; ++i) order[i] = &o->snapshots[i];
    qsort(order, o->snapshot_count, sizeof *order, vmax_span_cmp);
    for (i = 0; i < o->snapshot_count; ++i) {
        char *out = hex + 65 * (size_t)(order[i] - o->snapshots);
        if (order[i]->voxels != VMAX_VOXELS_SPAN) continue;
        if (i && order[i - 1]->voxels == VMAX_VOXELS_SPAN && !vmax_span_cmp(&order[i], &order[i - 1]))
            memcpy(out, hex + 65 * (size_t)(order[i - 1] - o->snapshots), 65);
        else vmax_sha256_of(order[i]->bytes, 2 * (size_t)order[i]->count, out);
    }
    free(order);
    return hex;
}

static int vmax_put_snapshot(vmax_buf *b, size_t i, const vmax_snapshot *s, const char *hex) {
    const vmax_stats *t = &s->stats;
    size_t k;
    if (!vmax_printf(b, "snapshot %lu session %lld chunk %lld type %lld\n", (unsigned long)i, (long long)s->session,
                     (long long)s->chunk, (long long)s->type))
        return 0;
    if (s->voxels == VMAX_VOXELS_SPAN) {
        if (!vmax_printf(b, "voxels first %lu count %lu %s\n", (unsigned long)s->first, (unsigned long)s->count, hex)) return 0;
    } else if (s->voxels == VMAX_VOXELS_EMPTY) {
        if (!vmax_printf(b, "voxels empty first %lu\n", (unsigned long)s->first)) return 0;
    } else if (!vmax_printf(b, "voxels absent\n")) return 0;
    if (!vmax_printf(b, "stats count %lld scount %lld order %lld", (long long)t->count, (long long)t->selected_count,
                     (long long)t->extent_order) ||
        !vmax_put_v4(b, "min", t->min) || !vmax_put_v4(b, "max", t->max) || !vmax_put_v4(b, "smin", t->selected_min) ||
        !vmax_put_v4(b, "smax", t->selected_max) || !vmax_put_v4(b, "emin", t->extent_min) ||
        !vmax_put_v4(b, "emax", t->extent_max) || !vmax_printf(b, " region "))
        return 0;
    if (!t->has_region) {
        if (!vmax_printf(b, "none")) return 0;
    } else if (!vmax_put_vector(b, t->region_min, 3) || !vmax_putc(b, ' ') || !vmax_put_vector(b, t->region_max, 3) ||
               !vmax_printf(b, " %d", t->flat ? 1 : 0))
        return 0;
    if (!vmax_printf(b, " psum ") || !(t->has_position_sum ? vmax_put_vector(b, t->position_sum, 3) : vmax_printf(b, "none")))
        return 0;
    if (!(t->has_extent_count ? vmax_printf(b, " ecnt %lld", (long long)t->extent_count) : vmax_printf(b, " ecnt none")))
        return 0;
    if (!vmax_printf(b, " spsum ") ||
        !(t->has_selected_position_sum ? vmax_put_vector(b, t->selected_position_sum, 3) : vmax_printf(b, "none")) ||
        !vmax_putc(b, '\n'))
        return 0;
    if (!s->mask[0] && !s->mask[1]) {
        if (!vmax_printf(b, "masks absent\n")) return 0;
    } else if (!vmax_printf(b, "masks") || !vmax_put_mask(b, "occupied", s->mask[0], s->mask_bytes[0]) ||
               !vmax_put_mask(b, "deselected", s->mask[1], s->mask_bytes[1]) || !vmax_putc(b, '\n'))
        return 0;
    if (!s->extras) return vmax_printf(b, "extras none\n");
    if (!vmax_printf(b, "extras ")) return 0;
    for (k = 0; k < s->extras_size; ++k)
        if (!vmax_printf(b, "%02x", s->extras[k])) return 0;
    return vmax_putc(b, '\n');
}

const char *vmax_object_summary(const vmax_object *o, char **text, size_t *size) {
    vmax_buf b = {0, 0, 0};
    const char *error = NULL;
    char hex[65], *spans = NULL;
    size_t i;
    *text = NULL;
    if (!vmax_printf(&b, "kind %s\n", o->kind == VMAX_CONTENTS ? "contents" : "history")) error = "out of memory";
    if (!error && o->kind == VMAX_CONTENTS) {
        vmax_sha256 sha;
        vmax_sha256_init(&sha);
        if (!(error = vmax_dump(o->metadata, &sha, 0))) {
            vmax_sha256_hex(&sha, hex);
            if (!vmax_printf(&b, "metadata %s\n", hex)) error = "out of memory";
        }
    }
    if (!error && (!vmax_printf(&b, "snapshots %lu\n", (unsigned long)o->snapshot_count) || !(spans = vmax_span_hashes(o))))
        error = "out of memory";
    for (i = 0; i < o->snapshot_count && !error; ++i)
        if (!vmax_put_snapshot(&b, i, &o->snapshots[i], spans + 65 * i)) error = "out of memory";
    free(spans);
    if (!error && o->kind == VMAX_CONTENTS) {
        vmax_geometry_hash g;
        vmax_sha256_init(&g.sha);
        g.count = 0;
        if (!(error = vmax_object_voxels(o, vmax_hash_voxel, &g))) {
            vmax_sha256_hex(&g.sha, hex);
            if (!vmax_printf(&b, "geometry %lu %s\n", (unsigned long)g.count, hex)) error = "out of memory";
        }
    }
    if (error || !vmax_putc(&b, 0)) {
        free(b.p);
        return error ? error : "out of memory";
    }
    *text = (char *)b.p;
    if (size) *size = b.n - 1;
    return NULL;
}

/* Inflate (RFC 1951) */

typedef struct {
    const uint8_t *in;
    size_t n, at;
    uint32_t bits;
    unsigned count;
    vmax_buf *out;
    size_t limit;
} vmax_inflater;

typedef struct { short count[16], symbol[288]; } vmax_huffman;

static int vmax_need(vmax_inflater *s, unsigned need, unsigned *v) {
    uint32_t value = s->bits;
    while (s->count < need) {
        if (s->at >= s->n) return 0;
        value |= (uint32_t)s->in[s->at++] << s->count;
        s->count += 8;
    }
    s->bits = need < 32 ? value >> need : 0;
    s->count -= need;
    *v = value & ((UINT32_C(1) << need) - 1);
    return 1;
}

/* 0 for a complete code, above 0 when incomplete, below 0 when oversubscribed. */
static int vmax_huffman_build(vmax_huffman *h, const short *length, int n) {
    short offs[16];
    int i, left = 1;
    memset(h->count, 0, sizeof h->count);
    for (i = 0; i < n; ++i) h->count[length[i]]++;
    for (i = 1; i < 16; ++i) {
        left <<= 1;
        left -= h->count[i];
        if (left < 0) return left;
    }
    offs[1] = 0;
    for (i = 1; i < 15; ++i) offs[i + 1] = (short)(offs[i] + h->count[i]);
    for (i = 0; i < n; ++i)
        if (length[i]) h->symbol[offs[length[i]]++] = (short)i;
    return left;
}

/* zlib accepts an incomplete literal or distance code only when it is a single one-bit code, or no code at all. */
static int vmax_huffman_usable(const vmax_huffman *h, int built, int n) {
    return built == 0 || (built > 0 && n == h->count[0] + h->count[1]);
}

static const char vmax_inflate_stop[] = "inflate stopped";

static int vmax_huffman_decode(vmax_inflater *s, const vmax_huffman *h) {
    int code = 0, first = 0, index = 0, len;
    for (len = 1; len < 16; ++len) {
        unsigned bit;
        if (!vmax_need(s, 1, &bit)) return -2;
        code |= (int)bit;
        if (code - h->count[len] < first) return h->symbol[index + (code - first)];
        index += h->count[len];
        first += h->count[len];
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

static const char *vmax_inflate_codes(vmax_inflater *s, const vmax_huffman *lencode, const vmax_huffman *distcode) {
    static const short lbase[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                    31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const short lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const short dbase[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                    193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static const short dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    for (;;) {
        int symbol = vmax_huffman_decode(s, lencode), full = 0;
        unsigned extra, k;
        size_t len, dist;
        if (symbol == -2) return vmax_inflate_stop;
        if (symbol < 0) return "invalid deflate code";
        if (symbol < 256) {
            if (s->out->n >= s->limit) return vmax_inflate_stop;
            if (!vmax_putc(s->out, symbol)) return "out of memory";
            continue;
        }
        if (symbol == 256) return NULL;
        symbol -= 257;
        if (symbol >= 29) return "invalid deflate length";
        if (!vmax_need(s, (unsigned)lext[symbol], &extra)) return vmax_inflate_stop;
        len = (size_t)lbase[symbol] + extra;
        symbol = vmax_huffman_decode(s, distcode);
        if (symbol == -2) return vmax_inflate_stop;
        if (symbol < 0 || symbol >= 30) return "invalid deflate distance";
        if (!vmax_need(s, (unsigned)dext[symbol], &extra)) return vmax_inflate_stop;
        dist = (size_t)dbase[symbol] + extra;
        if (dist > s->out->n) return "deflate distance beyond the output";
        if (len >= s->limit - s->out->n) {
            len = s->limit - s->out->n;
            full = 1;
        }
        if (!vmax_reserve(s->out, len)) return "out of memory";
        for (k = 0; k < len; ++k, ++s->out->n) s->out->p[s->out->n] = s->out->p[s->out->n - dist];
        if (full) return vmax_inflate_stop;
    }
}

static const char *vmax_inflate_dynamic(vmax_inflater *s) {
    static const short order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    short lengths[320];
    unsigned nlen, ndist, ncode, i, v;
    vmax_huffman lencode, distcode;
    int built;
    if (!vmax_need(s, 5, &nlen) || !vmax_need(s, 5, &ndist) || !vmax_need(s, 4, &ncode)) return vmax_inflate_stop;
    nlen += 257;
    ndist += 1;
    ncode += 4;
    if (nlen > 286 || ndist > 30) return "invalid deflate header";
    memset(lengths, 0, sizeof lengths);
    for (i = 0; i < ncode; ++i) {
        if (!vmax_need(s, 3, &v)) return vmax_inflate_stop;
        lengths[order[i]] = (short)v;
    }
    if (vmax_huffman_build(&lencode, lengths, 19)) return "invalid deflate code lengths";
    for (i = 0; i < nlen + ndist;) {
        int symbol = vmax_huffman_decode(s, &lencode);
        unsigned repeat;
        short value = 0;
        if (symbol == -2) return vmax_inflate_stop;
        if (symbol < 0) return "invalid deflate code lengths";
        if (symbol < 16) {
            lengths[i++] = (short)symbol;
            continue;
        }
        if (symbol == 16) {
            if (!i) return "invalid deflate code lengths";
            value = lengths[i - 1];
            if (!vmax_need(s, 2, &repeat)) return vmax_inflate_stop;
            repeat += 3;
        } else if (symbol == 17) {
            if (!vmax_need(s, 3, &repeat)) return vmax_inflate_stop;
            repeat += 3;
        } else {
            if (!vmax_need(s, 7, &repeat)) return vmax_inflate_stop;
            repeat += 11;
        }
        if (i + repeat > nlen + ndist) return "invalid deflate code lengths";
        while (repeat--) lengths[i++] = value;
    }
    if (!lengths[256]) return "deflate block without end code";
    built = vmax_huffman_build(&lencode, lengths, (int)nlen);
    if (!vmax_huffman_usable(&lencode, built, (int)nlen)) return "invalid deflate code lengths";
    built = vmax_huffman_build(&distcode, lengths + nlen, (int)ndist);
    if (!vmax_huffman_usable(&distcode, built, (int)ndist)) return "invalid deflate code lengths";
    return vmax_inflate_codes(s, &lencode, &distcode);
}

/* Raw deflate data into out, as zlib's inflate does with an output limit: decoding stops without error when the input
 * runs out, or when out holds limit bytes and the next symbol would add more. *ended is set when the final block
 * ended; *used receives the bytes read. */
static const char *vmax_inflate(const uint8_t *in, size_t n, vmax_buf *out, size_t limit, size_t *used, int *ended) {
    vmax_inflater s;
    unsigned last = 0, type;
    const char *error = NULL;
    memset(&s, 0, sizeof s);
    s.in = in;
    s.n = n;
    s.out = out;
    s.limit = limit;
    *ended = 0;
    do {
        if (!vmax_need(&s, 1, &last) || !vmax_need(&s, 2, &type)) error = vmax_inflate_stop;
        else if (type == 0) {
            size_t len, room;
            s.bits = 0;
            s.count = 0;
            if (s.n - s.at < 4) error = vmax_inflate_stop;
            else {
                len = vmax_le16(s.in + s.at);
                if (len != (~vmax_le16(s.in + s.at + 2) & 0xffffu)) return "invalid stored deflate block";
                s.at += 4;
                room = len;
                if (room > s.n - s.at) room = s.n - s.at;
                if (room > limit - out->n) room = limit - out->n;
                if (!vmax_put(out, s.in + s.at, room)) return "out of memory";
                s.at += room;
                if (room < len) error = vmax_inflate_stop;
            }
        } else if (type == 1) {
            vmax_huffman lencode, distcode;
            short lengths[288];
            int i;
            for (i = 0; i < 144; ++i) lengths[i] = 8;
            for (; i < 256; ++i) lengths[i] = 9;
            for (; i < 280; ++i) lengths[i] = 7;
            for (; i < 288; ++i) lengths[i] = 8;
            vmax_huffman_build(&lencode, lengths, 288);
            for (i = 0; i < 30; ++i) lengths[i] = 5;
            vmax_huffman_build(&distcode, lengths, 30);
            error = vmax_inflate_codes(&s, &lencode, &distcode);
        } else if (type == 2) error = vmax_inflate_dynamic(&s);
        else return "invalid deflate block type";
    } while (!error && !last);
    if (used) *used = s.at;
    if (error == vmax_inflate_stop) return NULL;
    if (!error) *ended = 1;
    return error;
}

/* PNG palette strips (docs/palette.md) */

/* As Python's zlib.decompressobj().decompress(data, max_length) reads it: no error for a stream cut short, and the
 * Adler-32 is only checked when the stream ends within the limit and its four bytes are present. */
static const char *vmax_zlib(const uint8_t *p, size_t n, vmax_buf *out, size_t limit) {
    size_t used, i;
    unsigned a = 1, b = 0;
    int ended;
    const char *error;
    if (n < 2) return NULL;
    if (((unsigned)p[0] << 8 | p[1]) % 31 || (p[0] & 15) != 8 || (p[0] >> 4) > 7 || (p[1] & 32)) return "invalid zlib header";
    if ((error = vmax_inflate(p + 2, n - 2, out, limit, &used, &ended)) || !ended || n - 2 - used < 4) return error;
    for (i = 0; i < out->n; ++i) {
        a = (a + out->p[i]) % 65521;
        b = (b + a) % 65521;
    }
    return VMAX_CHECKSUM_OK((uint32_t)b << 16 | a, (uint32_t)vmax_be(p + 2 + used, 4)) ? NULL : "zlib checksum mismatch";
}

/* A strip as Python's reference reads one: chunk CRCs are not checked and IEND is optional. */
static int vmax_png_strip(const uint8_t *p, size_t n, uint8_t *colors, size_t *count) {
    size_t at = 8, width = 0, bpp = 0, i, row_n;
    const uint8_t *header = NULL;
    vmax_buf idat = {0, 0, 0}, raw = {0, 0, 0};
    uint8_t *row;
    if (n < 8 || memcmp(p, "\x89PNG\r\n\x1a\n", 8)) return 0;
    while (n - at >= 8) {
        size_t len = (size_t)vmax_be(p + at, 4);
        const uint8_t *tag = p + at + 4;
        if (len > n - at - 8 || n - at - 8 - len < 4) goto fail;
        if (!memcmp(tag, "IHDR", 4) && len == 13) header = tag + 4;
        else if (!memcmp(tag, "IDAT", 4)) {
            if (!vmax_put(&idat, tag + 4, len)) goto fail;
        } else if (!memcmp(tag, "IEND", 4)) break;
        at += 12 + len;
    }
    if (!header) goto fail;
    width = (size_t)vmax_be(header, 4);
    if (vmax_be(header + 4, 4) != 1 || width < 1 || width > 256 || header[8] != 8 || (header[9] != 6 && header[9] != 2) ||
        header[10] || header[11] || header[12])
        goto fail;
    bpp = header[9] == 6 ? 4 : 3;
    row_n = 1 + width * bpp;
    if (vmax_zlib(idat.p, idat.n, &raw, row_n + 1) || raw.n < row_n || raw.p[0] > 4) goto fail;
    row = raw.p + 1;
    for (i = 0; i < width * bpp; ++i) {
        unsigned left = i >= bpp ? row[i - bpp] : 0;
        switch (raw.p[0]) {
        case 1: row[i] = (uint8_t)(row[i] + left); break;
        case 3: row[i] = (uint8_t)(row[i] + left / 2); break;
        case 4: row[i] = (uint8_t)(row[i] + left); break;
        default: break;
        }
    }
    *count = width < 255 ? width : 255;
    for (i = 0; i < *count; ++i) {
        memcpy(colors + 4 * i, row + bpp * i, bpp);
        if (bpp == 3) colors[4 * i + 3] = 255;
    }
    free(idat.p);
    free(raw.p);
    return 1;
fail:
    free(idat.p);
    free(raw.p);
    return 0;
}

/* JSON (RFC 8259) */

typedef struct { const uint8_t *p; size_t n, at; vmax_arena *a; } vmax_json;

static void vmax_json_space(vmax_json *j) {
    while (j->at < j->n && (j->p[j->at] == ' ' || j->p[j->at] == '\t' || j->p[j->at] == '\n' || j->p[j->at] == '\r'))
        ++j->at;
}

static int vmax_hex4(const uint8_t *p, uint32_t *v) {
    unsigned i;
    *v = 0;
    for (i = 0; i < 4; ++i) {
        unsigned c = p[i];
        *v <<= 4;
        if (c >= '0' && c <= '9') *v |= c - '0';
        else if (c >= 'a' && c <= 'f') *v |= c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') *v |= c - 'A' + 10;
        else return 0;
    }
    return 1;
}

/* Lone surrogate escapes are kept, encoded like other code points, as Python's json module does. */
static const char *vmax_json_string(vmax_json *j, vmax_value *out) {
    size_t start = ++j->at, end;
    int escaped = 0;
    uint8_t *text;
    size_t n = 0;
    for (end = start; end < j->n && j->p[end] != '"'; ++end) {
        if (j->p[end] < 0x20) return "control character in a JSON string";
        if (j->p[end] == '\\') {
            escaped = 1;
            if (++end == j->n) break;
        }
    }
    if (end >= j->n) return "unterminated JSON string";
    if (!vmax_utf8_valid(j->p + start, end - start)) return "invalid UTF-8 in JSON";
    j->at = end + 1;
    out->type = VMAX_STRING;
    out->s = j->p + start;
    out->n = end - start;
    if (!escaped) return NULL;
    if (!(text = (uint8_t *)vmax_alloc(j->a, end - start))) return "out of memory";
    while (start < end) {
        uint32_t c = j->p[start++], low;
        if (c != '\\') {
            text[n++] = (uint8_t)c;
            continue;
        }
        c = j->p[start++];
        switch (c) {
        case '"': case '\\': case '/': text[n++] = (uint8_t)c; break;
        case 'b': text[n++] = 8; break;
        case 'f': text[n++] = 12; break;
        case 'n': text[n++] = 10; break;
        case 'r': text[n++] = 13; break;
        case 't': text[n++] = 9; break;
        case 'u':
            if (end - start < 4 || !vmax_hex4(j->p + start, &c)) return "invalid JSON escape";
            start += 4;
            if (c >= 0xd800 && c < 0xdc00 && end - start >= 6 && j->p[start] == '\\' && j->p[start + 1] == 'u') {
                if (!vmax_hex4(j->p + start + 2, &low)) return "invalid JSON escape";
                if (low >= 0xdc00 && low < 0xe000) {
                    start += 6;
                    c = 0x10000 + ((c - 0xd800) << 10) + (low - 0xdc00);
                }
            }
            n += vmax_utf8_put(text + n, c);
            break;
        default:
            return "invalid JSON escape";
        }
    }
    out->s = text;
    out->n = n;
    return NULL;
}

/* Integers keep their text; other numbers are doubles, with NaN and Infinity accepted as Python's json module does. */
static const char *vmax_json_number(vmax_json *j, vmax_value *out) {
    size_t start = j->at, digits;
    int integer = 1, negative = 0;
    uint64_t magnitude = 0, limit;
    char small[64], *copy = small;
    const uint8_t *p = j->p;
    if (j->at < j->n && p[j->at] == '-') {
        negative = 1;
        ++j->at;
    }
    if (j->at < j->n && p[j->at] == '0') ++j->at;
    else if (j->at < j->n && p[j->at] >= '1' && p[j->at] <= '9')
        while (j->at < j->n && p[j->at] >= '0' && p[j->at] <= '9') ++j->at;
    else return "invalid JSON number";
    digits = j->at;
    if (j->at < j->n && p[j->at] == '.') {
        integer = 0;
        if (++j->at == j->n || p[j->at] < '0' || p[j->at] > '9') return "invalid JSON number";
        while (j->at < j->n && p[j->at] >= '0' && p[j->at] <= '9') ++j->at;
    }
    if (j->at < j->n && (p[j->at] == 'e' || p[j->at] == 'E')) {
        integer = 0;
        ++j->at;
        if (j->at < j->n && (p[j->at] == '+' || p[j->at] == '-')) ++j->at;
        if (j->at == j->n || p[j->at] < '0' || p[j->at] > '9') return "invalid JSON number";
        while (j->at < j->n && p[j->at] >= '0' && p[j->at] <= '9') ++j->at;
    }
    if (integer) {
        size_t i;
        out->width = 8;
        limit = negative ? (uint64_t)1 << 63 : ((uint64_t)1 << 63) - 1;
        for (i = start + negative; i < digits; ++i) {
            unsigned d = p[i] - '0';
            if (magnitude > (limit - d) / 10) {
                out->width = 0;
                break;
            }
            magnitude = magnitude * 10 + d;
        }
    }
    if (j->at - start >= sizeof small && !(copy = (char *)malloc(j->at - start + 1))) return "out of memory";
    memcpy(copy, p + start, j->at - start);
    copy[j->at - start] = 0;
    out->d = strtod(copy, NULL);
    if (copy != small) free(copy);
    if (out->d - out->d != 0) return "JSON number is not finite";
    if (!integer) {
        out->type = VMAX_REAL;
        out->width = 8;
        return NULL;
    }
    out->type = VMAX_INT;
    if (out->d == 0) out->d = 0;
    out->u = negative ? 0 - magnitude : magnitude;
    out->hi = negative && magnitude ? ~(uint64_t)0 : 0;
    out->s = p + start;
    out->n = j->at - start;
    return NULL;
}

static const char *vmax_json_value(vmax_json *j, vmax_value *out, int depth) {
    const char *error = NULL;
    memset(out, 0, sizeof *out);
    if (depth > VMAX_MAX_DEPTH) return "JSON nested too deeply";
    vmax_json_space(j);
    if (j->at >= j->n) return "truncated JSON";
    switch (j->p[j->at]) {
    case '{':
    case '[': {
        int object = j->p[j->at] == '{';
        vmax_list list = {0, 0, 0};
        ++j->at;
        vmax_json_space(j);
        if (j->at < j->n && j->p[j->at] == (object ? '}' : ']')) ++j->at;
        else
            for (;;) {
                vmax_value item;
                if (object) {
                    vmax_json_space(j);
                    if (j->at >= j->n || j->p[j->at] != '"') { error = "expected a JSON key"; break; }
                    if ((error = vmax_json_string(j, &item))) break;
                    if (!vmax_list_push(&list, &item)) { error = "out of memory"; break; }
                    vmax_json_space(j);
                    if (j->at >= j->n || j->p[j->at] != ':') { error = "expected ':' in JSON"; break; }
                    ++j->at;
                }
                if ((error = vmax_json_value(j, &item, depth + 1))) break;
                if (!vmax_list_push(&list, &item)) { error = "out of memory"; break; }
                vmax_json_space(j);
                if (j->at < j->n && j->p[j->at] == ',') {
                    ++j->at;
                    continue;
                }
                if (j->at < j->n && j->p[j->at] == (object ? '}' : ']')) {
                    ++j->at;
                    break;
                }
                error = "malformed JSON container";
                break;
            }
        if (error) {
            free(list.items);
            return error;
        }
        out->type = object ? VMAX_DICT : VMAX_ARRAY;
        if ((error = vmax_list_finish(&list, j->a, out))) return error;
        if (object) {
            out->n /= 2;
            return vmax_dedupe_keys(out, 1);
        }
        return NULL;
    }
    case '"':
        return vmax_json_string(j, out);
    case 't':
    case 'f':
    case 'n': {
        static const char *const words[3] = {"true", "false", "null"};
        unsigned w = j->p[j->at] == 't' ? 0 : j->p[j->at] == 'f' ? 1 : 2;
        size_t len = strlen(words[w]);
        if (j->n - j->at < len || memcmp(j->p + j->at, words[w], len)) return "invalid JSON literal";
        j->at += len;
        out->type = w == 2 ? VMAX_NULL : VMAX_BOOL;
        out->u = w == 0;
        return NULL;
    }
    default:
        return vmax_json_number(j, out);
    }
}

static const char *vmax_json_parse(const uint8_t *data, size_t size, vmax_arena *a, vmax_value **root) {
    vmax_json j;
    const char *error;
    j.p = data;
    j.n = size;
    j.at = 0;
    j.a = a;
    if (!(*root = vmax_node(a, VMAX_NULL))) return "out of memory";
    if ((error = vmax_json_value(&j, *root, 0))) return error;
    vmax_json_space(&j);
    return j.at == j.n ? NULL : "trailing data after JSON";
}

const char *vmax_json_read(const uint8_t *data, size_t size, vmax_value **root, void **owner) {
    vmax_arena *a = vmax_arena_new();
    uint8_t *copy;
    const char *error;
    *owner = NULL;
    if (!a) return "out of memory";
    if (!(copy = (uint8_t *)vmax_alloc(a, size))) error = "out of memory";
    else {
        if (size) memcpy(copy, data, size);
        error = vmax_json_parse(copy, size, a, root);
    }
    if (error) vmax_owner_free(a);
    else *owner = a;
    return error;
}

/* Zip archives, read as Python's zipfile reads them: ZIP64, data before the archive, names cut at NUL. A file is read
 * and checked when the scene first uses it. */

typedef struct {
    const uint8_t *name, *raw;     /* name: as listed, cut at the first NUL; raw: as stored */
    size_t name_n, raw_n, index;
    uint64_t compressed, size, offset;
    uint32_t crc;
    unsigned method, flags;
    const uint8_t *data;
    size_t data_n;
} vmax_zip_entry;

typedef struct vmax_file {
    struct vmax_file *next;
    const uint8_t *name, *data;
    size_t name_n, data_n;
} vmax_file;

typedef struct {
    const char *dir;
    vmax_file *files;              /* directory files read so far */
    const char *listing;           /* the directory's names, each ended by NUL; NULL until first needed */
    size_t listing_n;
    const uint8_t *zip;
    size_t zip_n, entry_count, used;
    vmax_zip_entry *entries;
    vmax_zip_entry **sorted;       /* by name, then position */
    const uint8_t *prefix;
    size_t prefix_n;
} vmax_source;

static int vmax_bytes_cmp(const uint8_t *a, size_t an, const uint8_t *b, size_t bn) {
    int c = an < bn ? (an ? memcmp(a, b, an) : 0) : (bn ? memcmp(a, b, bn) : 0);
    return c ? c : (an > bn) - (an < bn);
}

static int vmax_zip_entry_cmp(const void *a, const void *b) {
    const vmax_zip_entry *x = *(const vmax_zip_entry *const *)a, *y = *(const vmax_zip_entry *const *)b;
    int c = vmax_bytes_cmp(x->name, x->name_n, y->name, y->name_n);
    return c ? c : (x->index > y->index) - (x->index < y->index);
}

static const char *vmax_zip_extra(vmax_zip_entry *e, const uint8_t *x, size_t n) {
    while (n >= 4) {
        size_t len = vmax_le16(x + 2);
        if (len + 4 > n) return "corrupt zip extra field";
        if (vmax_le16(x) == 1) {
            const uint8_t *d = x + 4;
            size_t left = len;
            if (e->size == 0xffffffffu) {
                if (left < 8) return "corrupt zip64 extra field";
                e->size = vmax_le64(d);
                d += 8;
                left -= 8;
            }
            if (e->compressed == 0xffffffffu) {
                if (left < 8) return "corrupt zip64 extra field";
                e->compressed = vmax_le64(d);
                d += 8;
                left -= 8;
            }
            if (e->offset == 0xffffffffu) {
                if (left < 8) return "corrupt zip64 extra field";
                e->offset = vmax_le64(d);
            }
        }
        x += len + 4;
        n -= len + 4;
    }
    return NULL;
}

static const unsigned short vmax_cp437[128] = {
    0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7, 0x00EA, 0x00EB, 0x00E8, 0x00EF,
    0x00EE, 0x00EC, 0x00C4, 0x00C5, 0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9,
    0x00FF, 0x00D6, 0x00DC, 0x00A2, 0x00A3, 0x00A5, 0x20A7, 0x0192, 0x00E1, 0x00ED, 0x00F3, 0x00FA,
    0x00F1, 0x00D1, 0x00AA, 0x00BA, 0x00BF, 0x2310, 0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB,
    0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556, 0x2555, 0x2563, 0x2551, 0x2557,
    0x255D, 0x255C, 0x255B, 0x2510, 0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F,
    0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567, 0x2568, 0x2564, 0x2565, 0x2559,
    0x2558, 0x2552, 0x2553, 0x256B, 0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580,
    0x03B1, 0x00DF, 0x0393, 0x03C0, 0x03A3, 0x03C3, 0x00B5, 0x03C4, 0x03A6, 0x0398, 0x03A9, 0x03B4,
    0x221E, 0x03C6, 0x03B5, 0x2229, 0x2261, 0x00B1, 0x2265, 0x2264, 0x2320, 0x2321, 0x00F7, 0x2248,
    0x00B0, 0x2219, 0x00B7, 0x221A, 0x207F, 0x00B2, 0x25A0, 0x00A0};

/* An entry name without the UTF-8 flag (bit 11) is CP437, as Python's zipfile and ZIPFoundation read it. */
static const char *vmax_zip_cp437(vmax_arena *a, vmax_zip_entry *e) {
    size_t i, k = 0;
    uint8_t *name;
    for (i = 0; i < e->name_n && e->name[i] < 0x80; ++i) continue;
    if (i == e->name_n) return NULL;
    if (!(name = (uint8_t *)vmax_alloc(a, 3 * e->name_n))) return "out of memory";
    for (i = 0; i < e->name_n; ++i)
        k += vmax_utf8_put(name + k, e->name[i] < 0x80 ? e->name[i] : vmax_cp437[e->name[i] - 0x80]);
    e->name = name;
    e->name_n = k;
    return NULL;
}

static const char *vmax_zip_index(vmax_ctx *c, const uint8_t *z, size_t n, vmax_source *src) {
    size_t eocd, at, end, count = 0, cap = 0, i, window, name_n, extra_n, comment_n;
    uint64_t size, offset, location, entries;
    if (n < 22) return "not a zip archive";
    if (vmax_le32(z + n - 22) == UINT32_C(0x06054b50) && !vmax_le16(z + n - 2)) eocd = n - 22;
    else {
        window = n > 65536 + 22 ? n - 65536 - 22 : 0;
        for (eocd = n - 4; eocd > window && vmax_le32(z + eocd) != UINT32_C(0x06054b50); --eocd) {
        }
        if (vmax_le32(z + eocd) != UINT32_C(0x06054b50) || n - eocd < 22) return "zip end of central directory not found";
    }
    entries = vmax_le16(z + eocd + 10);
    size = vmax_le32(z + eocd + 12);
    offset = vmax_le32(z + eocd + 16);
    location = eocd;
    if (eocd >= 20 && vmax_le32(z + eocd - 20) == UINT32_C(0x07064b50)) {
        if (vmax_le32(z + eocd - 16) || vmax_le32(z + eocd - 4) > 1) return "multi-disk zip archives are not supported";
        if (eocd >= 76 && vmax_le32(z + eocd - 76) == UINT32_C(0x06064b50)) {
            entries = vmax_le64(z + eocd - 76 + 32);
            size = vmax_le64(z + eocd - 76 + 40);
            offset = vmax_le64(z + eocd - 76 + 48);
            location = eocd - 76;
        }
    }
    if (size > location || offset != location - size) return "zip central directory does not end at its end record";
    at = (size_t)offset;
    end = (size_t)location;
    src->zip = z;
    src->zip_n = n;
    for (; entries; --entries) {
        vmax_zip_entry *e;
        const uint8_t *h = z + at;
        const char *error;
        if (end - at < 46) return "truncated zip central directory";
        if (vmax_le32(h) != UINT32_C(0x02014b50)) return "malformed zip central directory";
        name_n = vmax_le16(h + 28);
        extra_n = vmax_le16(h + 30);
        comment_n = vmax_le16(h + 32);
        if (name_n + extra_n + comment_n > end - at - 46) return "truncated zip central directory";
        if (h[6] > 63) return "unsupported zip version";
        if (count == cap) {
            size_t grown = cap ? 2 * cap : 16;
            vmax_zip_entry *list = (vmax_zip_entry *)vmax_alloc_array(c->a, grown, sizeof *list);
            if (!list) return "out of memory";
            if (count) memcpy(list, src->entries, count * sizeof *list);
            src->entries = list;
            cap = grown;
        }
        e = &src->entries[count];
        memset(e, 0, sizeof *e);
        e->index = count;
        e->flags = vmax_le16(h + 8);
        e->method = vmax_le16(h + 10);
        e->crc = vmax_le32(h + 16);
        e->compressed = vmax_le32(h + 20);
        e->size = vmax_le32(h + 24);
        e->offset = vmax_le32(h + 42);
        at += 46;
        e->raw = z + at;
        e->raw_n = name_n;
        e->name = e->raw;
        e->name_n = name_n && memchr(e->raw, 0, name_n) ? (size_t)((const uint8_t *)memchr(e->raw, 0, name_n) - e->raw) : name_n;
        if ((e->flags & 0x800) && !vmax_utf8_valid(e->raw, name_n)) return "invalid UTF-8 zip entry name";
        if (!(e->flags & 0x800) && (error = vmax_zip_cp437(c->a, e))) return error;
        at += name_n;
        if ((error = vmax_zip_extra(e, z + at, extra_n))) return error;
        at += extra_n + comment_n;
        ++count;
    }
    if (at != end) return "zip central directory holds more than its entry count";
    src->entry_count = count;
    if (count && !(src->sorted = (vmax_zip_entry **)vmax_alloc_array(c->a, count, sizeof *src->sorted))) return "out of memory";
    for (i = 0; i < count; ++i) src->sorted[i] = &src->entries[i];
    if (count) qsort(src->sorted, count, sizeof *src->sorted, vmax_zip_entry_cmp);
    return NULL;
}

static const char *vmax_zip_read(vmax_ctx *c, vmax_source *src, vmax_zip_entry *e) {
    const uint8_t *z = src->zip;
    size_t at, data, available;
    const char *error;
    if (src->zip_n < 30 || e->offset > src->zip_n - 30) return "truncated zip entry header";
    at = (size_t)e->offset;
    if (vmax_le32(z + at) != UINT32_C(0x04034b50)) return "malformed zip entry header";
    data = at + 30 + vmax_le16(z + at + 26) + vmax_le16(z + at + 28);
    if (e->flags & 0x60) return "unsupported zip entry";
    if (vmax_le16(z + at + 26) != e->raw_n || at + 30 + e->raw_n > src->zip_n || memcmp(z + at + 30, e->raw, e->raw_n))
        return "zip entry names differ";
    if (e->flags & 1) return "encrypted zip entries are not supported";
    if (data > src->zip_n) return "truncated zip entry";
    available = src->zip_n - data;
    if (e->compressed < available) available = (size_t)e->compressed;
    if (e->method == 0) {
        if (available < e->compressed && available < e->size) return "truncated zip entry";
        e->data = z + data;
        e->data_n = available < e->size ? available : (size_t)e->size;
    } else if (e->method == 8) {
        vmax_buf b = {0, 0, 0};
        size_t used;
        int ended;
        if ((error = vmax_inflate(z + data, available, &b, (size_t)e->size, &used, &ended)) ||
            (!ended && b.n < e->size && available < e->compressed && (error = "truncated zip entry"))) {
            free(b.p);
            return error;
        }
        if ((error = vmax_keep(c, &b, &e->data, &e->data_n))) return error;
    } else return "unsupported zip compression method";
    if (!VMAX_CHECKSUM_OK(vmax_crc32(e->data, e->data_n, 0), e->crc)) return "zip entry checksum mismatch";
    src->used += e->data_n;
    return NULL;
}

static vmax_zip_entry *vmax_zip_find(const vmax_source *src, const uint8_t *name, size_t name_n) {
    size_t lo = 0, hi = src->entry_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const vmax_zip_entry *e = src->sorted[mid];
        if (vmax_bytes_cmp(e->name, e->name_n, name, name_n) <= 0) lo = mid + 1;
        else hi = mid;
    }
    return lo && !vmax_bytes_cmp(src->sorted[lo - 1]->name, src->sorted[lo - 1]->name_n, name, name_n) ? src->sorted[lo - 1]
                                                                                                        : NULL;
}

static int vmax_zip_listed(const vmax_source *src, const vmax_zip_entry *e) {
    return e->name_n && e->name[e->name_n - 1] != '/' && e->name_n >= src->prefix_n &&
           !memcmp(e->name, src->prefix, src->prefix_n) && !(e->name_n >= 9 && !memcmp(e->name, "__MACOSX/", 9));
}

static const char *vmax_zip_open(vmax_ctx *c, const uint8_t *z, size_t n, vmax_source *src) {
    const char *error;
    size_t i;
    if ((error = vmax_zip_index(c, z, n, src))) return error;
    src->prefix = (const uint8_t *)"";
    src->prefix_n = 0;
    if (!vmax_zip_find(src, (const uint8_t *)"scene.json", 10))
        for (i = 0; i < src->entry_count; ++i) {
            const vmax_zip_entry *e = &src->entries[i];
            const uint8_t *slash = e->name_n ? (const uint8_t *)memchr(e->name, '/', e->name_n) : NULL;
            size_t root = slash ? (size_t)(slash - e->name) : 0;
            if (slash && e->name[e->name_n - 1] != '/' && root >= 5 && !memcmp(slash - 5, ".vmax", 5) &&
                (!src->prefix_n || vmax_bytes_cmp(e->name, root, src->prefix, src->prefix_n - 1) < 0)) {
                src->prefix = e->name;
                src->prefix_n = root + 1;
            }
        }
    return NULL;
}

static const char vmax_too_large[] =
    "scene files read past max_decoded; pass a larger max_decoded (--max-decoded-mib) to read it";

/* Follows symbolic links. 0 read, 1 missing or not a regular file, -1 read or memory error, -2 larger than limit */
static int vmax_read_regular(const char *path, size_t limit, uint8_t **data, size_t *size) {
    vmax_buf b = {0, 0, 0};
    int r = 0;
    *data = NULL;
    *size = 0;
#ifdef VMAX_POSIX
    struct stat st;
    long got = 1;
    int f = open(path, O_RDONLY | O_NONBLOCK);
    if (f < 0) return 1;
    if (fstat(f, &st) || !S_ISREG(st.st_mode)) r = 1;
    else if ((uint64_t)st.st_size > limit) r = -2;
    while (!r && got > 0) {
        if (b.n > limit) r = -2;
        else if (!vmax_reserve(&b, 65536) || (got = (long)read(f, b.p + b.n, 65536)) < 0) r = -1;
        else b.n += (size_t)got;
    }
    close(f);
#else
    size_t got = 1;
    FILE *f = fopen(path, "rb");
    if (!f) return 1;
    while (!r && got) {
        if (b.n > limit) r = -2;
        else if (!vmax_reserve(&b, 65536)) r = -1;
        else b.n += got = fread(b.p + b.n, 1, 65536, f);
    }
    if (!r && ferror(f)) r = -1;
    fclose(f);
#endif
    if (!r && b.n > limit) r = -2;
    if (!r && !b.p && !(b.p = (uint8_t *)malloc(1))) r = -1;
    if (r) {
        free(b.p);
        b.p = NULL;
        b.n = 0;
    }
    *data = b.p;
    *size = b.n;
    return r;
}

/* Whether the directory lists the name byte for byte, as a ZIP would, also where the filesystem ignores case.
 * 1 listed, 0 not, -1 out of memory. */
static int vmax_dir_lists(vmax_ctx *c, vmax_source *src, const uint8_t *name, size_t name_n) {
#ifdef VMAX_POSIX
    const char *at, *end;
    if (!src->listing) {
        vmax_buf b = {0, 0, 0};
        DIR *d = opendir(src->dir);
        struct dirent *e;
        int ok = 1;
        while (d && ok && (e = readdir(d))) ok = vmax_put(&b, e->d_name, strlen(e->d_name) + 1);
        if (d) closedir(d);
        if (!ok || (b.p && !vmax_adopt(c->a, b.p))) {
            if (!ok) free(b.p);
            return -1;
        }
        src->listing = b.p ? (const char *)b.p : "";
        src->listing_n = b.n;
    }
    for (at = src->listing, end = at + src->listing_n; at < end; at += strlen(at) + 1)
        if (strlen(at) == name_n && !memcmp(at, name, name_n)) return 1;
    return 0;
#else
    (void)c, (void)src, (void)name, (void)name_n;
    return 1;
#endif
}

/* A directory file. 1 found, 0 missing or not a regular file, -1 error */
static int vmax_dir_read(vmax_ctx *c, vmax_source *src, const uint8_t *name, size_t name_n, const char **error) {
    size_t dir_n = strlen(src->dir), n;
    char *path = (char *)vmax_alloc(c->a, dir_n + name_n + 2);
    vmax_file *f = (vmax_file *)vmax_alloc(c->a, sizeof *f);
    uint8_t *data;
    int r;
    if (!path || !f || (r = vmax_dir_lists(c, src, name, name_n)) < 0) {
        *error = "out of memory";
        return -1;
    }
    if (!r) return 0;
    memcpy(path, src->dir, dir_n);
    path[dir_n] = '/';
    memcpy(path + dir_n + 1, name, name_n);
    path[dir_n + 1 + name_n] = 0;
    if ((r = vmax_read_regular(path, (size_t)(c->room - src->used), &data, &n)) == -2) {
        *error = vmax_too_large;
        return -1;
    }
    if (r) return 0;
    if (!vmax_adopt(c->a, data)) {
        *error = "out of memory";
        return -1;
    }
    src->used += n;
    f->name = (const uint8_t *)path + dir_n + 1;
    f->name_n = name_n;
    f->data = data;
    f->data_n = n;
    f->next = src->files;
    src->files = f;
    return 1;
}

/* 1 found, 0 missing, -1 error */
static int vmax_source_read(vmax_ctx *c, vmax_source *src, const uint8_t *name, size_t name_n, const uint8_t **out,
                            size_t *n, const char **error) {
    if (memchr(name, 0, name_n)) return 0;
    if (src->dir) {
        vmax_file *f;
        int r;
        for (f = src->files; f && (f->name_n != name_n || memcmp(f->name, name, name_n)); f = f->next) continue;
        if (!f && (r = vmax_dir_read(c, src, name, name_n, error)) <= 0) return r;
        f = f ? f : src->files;
        *out = f->data;
        *n = f->data_n;
        return 1;
    } else {
        uint8_t *full = (uint8_t *)malloc(src->prefix_n + name_n + 1);
        vmax_zip_entry *e;
        if (!full) {
            *error = "out of memory";
            return -1;
        }
        memcpy(full, src->prefix, src->prefix_n);
        memcpy(full + src->prefix_n, name, name_n);
        e = vmax_zip_find(src, full, src->prefix_n + name_n);
        free(full);
        if (!e || !vmax_zip_listed(src, e)) return 0;
        if (!e->data) {
            const char *failure = e->size > c->room - src->used ? vmax_too_large : vmax_zip_read(c, src, e);
            if (failure) {
                e->data = NULL;
                *error = failure;
                return -1;
            }
        }
        *out = e->data;
        *n = e->data_n;
        return 1;
    }
}

/* Palettes (docs/palette.md "Reading") */

static int vmax_text_is(const vmax_value *v, const char *s) { return vmax_is(v, VMAX_STRING) && vmax_is_key(v, s); }

static int vmax_number(const vmax_value *v, double *out) {
    if (!v || (v->type != VMAX_INT && v->type != VMAX_REAL)) return 0;
    if (v->type == VMAX_INT && v->s) *out = v->d;
    else vmax_real_value(v, out);
    return 1;
}

static int vmax_settings_count(const vmax_value *root) {
    static const char *const mixes[] = {"n",  "r",  "v",  "w",  "p",   "ng",  "rg",  "vg",  "wg",  "pg", "nd", "rd",
                                        "vd", "wd", "pd", "ndg", "rdg", "vdg", "wdg", "pdg", "u",  "dg", "dr"};
    const vmax_value *cmt = vmax_dict_get(root, "cmt");
    double ignored;
    size_t i;
    if (!vmax_is(root, VMAX_DICT) || !vmax_is(vmax_dict_get(root, "indices"), VMAX_ARRAY) ||
        !vmax_is(vmax_dict_get(root, "current"), VMAX_INT) || !vmax_is(vmax_dict_get(root, "name"), VMAX_STRING) ||
        !vmax_is(vmax_dict_get(root, "type"), VMAX_INT) || !vmax_number(vmax_dict_get(root, "transparency"), &ignored))
        return 0;
    if (!cmt) return 1;
    for (i = 0; i < sizeof mixes / sizeof *mixes; ++i)
        if (vmax_text_is(cmt, mixes[i])) return 1;
    return 0;
}

/* A file name the scene may use: a non-empty string other than . and .. without / or \. */
static int vmax_plain_name(const vmax_value *v) {
    return vmax_is(v, VMAX_STRING) && v->n && !(v->n == 1 && v->s[0] == '.') && !(v->n == 2 && !memcmp(v->s, "..", 2)) &&
           !memchr(v->s, '/', v->n) && !memchr(v->s, '\\', v->n);
}

static const char *vmax_read_palette(vmax_ctx *c, vmax_source *src, const vmax_value *pal, vmax_palette *p) {
    const uint8_t *data, *png = NULL;
    size_t n, png_n = 0;
    const char *error = NULL;
    vmax_value *root;
    int r, strip;
    memset(p, 0, sizeof *p);
    if (!vmax_plain_name(pal)) return NULL;
    if (pal->n >= 4 && !memcmp(pal->s + pal->n - 4, ".png", 4)) {
        uint8_t *name = (uint8_t *)malloc(pal->n + 13);
        if (!name) return "out of memory";
        memcpy(name, pal->s, pal->n - 4);
        memcpy(name + pal->n - 4, ".settings.vmaxpsb", 17);
        r = vmax_source_read(c, src, name, pal->n + 13, &data, &n, &error);
        free(name);
    } else r = vmax_source_read(c, src, pal->s, pal->n, &data, &n, &error);
    if (r < 0) return error;
    if (r && !vmax_bplist_parse(data, n, c->a, &root) && vmax_settings_count(root)) p->settings = root;
    r = vmax_source_read(c, src, pal->s, pal->n, &png, &png_n, &error);
    if (r < 0) return error;
    strip = r && vmax_png_strip(png, png_n, p->colors, &p->color_count);
    if (!strip) p->color_count = 0;
    if (p->settings) {
        const vmax_value *colors = vmax_dict_get(p->settings, "colors");
        p->source = VMAX_PALETTE_SETTINGS;
        if (vmax_is(colors, VMAX_DATA) && !(colors->n >= 8 && !memcmp(colors->s, "bplist00", 8)) && colors->n % 4 == 0) {
            p->color_count = colors->n / 4 < 255 ? colors->n / 4 : 255;
            if (p->color_count) memcpy(p->colors, colors->s, 4 * p->color_count);
        } else if (strip) p->source = VMAX_PALETTE_SETTINGS_PNG;
        else p->color_count = 0;
        return NULL;
    }
    p->source = strip ? VMAX_PALETTE_PNG : r ? VMAX_PALETTE_PICTURE : VMAX_PALETTE_DEFAULT;
    return NULL;
}

/* Scenes (SPEC §1, docs/scene-json.md, interop/vectors/README.md "Scene summary") */

static const char *vmax_scene_contents(vmax_ctx *c, vmax_source *src, vmax_scene_object *o) {
    const vmax_value *name = vmax_dict_get(o->json, "data");
    const uint8_t *data;
    size_t n;
    const char *error = NULL;
    vmax_buf b = {0, 0, 0};
    uint64_t file = 0;
    int r;
    if (!vmax_plain_name(name)) {
        o->contents_state = VMAX_CONTENTS_ERROR;
        o->contents_error = "the data value names no file";
        return NULL;
    }
    if ((r = vmax_source_read(c, src, name->s, name->n, &data, &n, &error)) < 0) return error;
    if (!r) {
        o->contents_state = VMAX_CONTENTS_MISSING;
        return NULL;
    }
    if (name->n >= 8 && !memcmp(name->s + name->n - 8, ".scndata", 8)) {
        int voxels = n >= 5 && !memcmp(data, "VXC\032", 4) && (data[4] & 0xc0) == 0x80;
        size_t end, i;
        if (!voxels && n >= 3 && !memcmp(data, "bvx", 3) &&
            !vmax_unsized_lzfse(c, data, n, c->budget < VMAX_LIMIT ? c->budget : VMAX_LIMIT, &b, &end)) {
            for (voxels = 1, i = 0; b.n >= 15 && i <= b.n - 15 && voxels; ++i)
                if (!memcmp(b.p + i, "NSKeyedArchiver", 15)) voxels = 0;
            c->inflated += b.n;
            data = b.p;
            n = b.n;
        }
        if (!voxels) o->contents_state = VMAX_CONTENTS_MESH;
    }
    if (o->contents_state != VMAX_CONTENTS_MESH) {
        uint8_t *owned = data == b.p ? b.p : NULL;
        if (owned) b.p = NULL;
        if ((o->contents_error = vmax_object_load(data, n, VMAX_CONTENTS, &o->contents,
                                                  c->inflated < c->room ? c->room - c->inflated : 0, VMAX_LIMIT,
                                                  &file, owned, NULL, 0)))
            o->contents_state = VMAX_CONTENTS_ERROR;
    }
    free(b.p);
    c->inflated += file;
    return c->inflated > c->room ? vmax_scene_over : NULL;
}

/* For each object, the first object whose key names the same file: a package file is decoded once per scene. */
static size_t *vmax_first_use(const vmax_scene *s, const char *key) {
    size_t i, k = 0, n = s->object_count ? s->object_count : 1, *first = (size_t *)malloc(n * sizeof *first);
    vmax_key_ref *refs = (vmax_key_ref *)malloc(n * sizeof *refs);
    if (!first || !refs) {
        free(first);
        free(refs);
        return NULL;
    }
    for (i = 0; i < s->object_count; ++i) {
        const vmax_value *v = vmax_dict_get(s->objects[i].json, key);
        first[i] = i;
        if (vmax_is(v, VMAX_STRING)) {
            refs[k].s = v->s;
            refs[k].n = v->n;
            refs[k++].index = i;
        }
    }
    qsort(refs, k, sizeof *refs, vmax_key_cmp);
    for (i = 1; i < k; ++i)
        if (!vmax_bytes_cmp(refs[i].s, refs[i].n, refs[i - 1].s, refs[i - 1].n)) first[refs[i].index] = first[refs[i - 1].index];
    free(refs);
    return first;
}

static const char *vmax_scene_read(vmax_ctx *c, vmax_source *src, vmax_scene *s) {
    const uint8_t *data;
    size_t n, i, *data_first = NULL, *pal_first = NULL;
    const char *error = NULL;
    vmax_value *root;
    const vmax_value *version, *objects, *groups;
    int r = vmax_source_read(c, src, (const uint8_t *)"scene.json", 10, &data, &n, &error), pairs;
    if (r < 0) return error;
    if (!r) return "scene.json is missing";
    if ((error = vmax_json_parse(data, n, c->a, &root))) return error;
    s->json = root;
    version = vmax_dict_get(root, "v");
    objects = vmax_dict_get(root, "objects");
    groups = vmax_dict_get(root, "groups");
    if (!vmax_is(root, VMAX_DICT) || !vmax_is(version, VMAX_INT) || !vmax_is(objects, VMAX_ARRAY)) return "scene.json needs v and objects";
    if (groups && !vmax_is(groups, VMAX_ARRAY)) return "scene.json groups is not an array";
    if (version->width != 8) return "scene version out of range";
    s->version = (int64_t)version->u;
    pairs = s->version == 2 && objects->n && objects->items[0].type == VMAX_STRING;
    if (pairs) {
        if (objects->n % 2) return "version 2 objects must alternate an ID string and an object";
        for (i = 0; i < objects->n; i += 2)
            if (objects->items[i].type != VMAX_STRING || objects->items[i + 1].type != VMAX_DICT)
                return "version 2 objects must alternate an ID string and an object";
    }
    n = pairs ? objects->n / 2 : objects->n;
    if (n && !(s->objects = (vmax_scene_object *)vmax_alloc_array(c->a, n, sizeof(vmax_scene_object)))) return "out of memory";
    if (n) memset(s->objects, 0, n * sizeof(vmax_scene_object));
    s->object_count = n;
    for (i = 0; i < n; ++i) {
        vmax_scene_object *o = &s->objects[i];
        o->json = &objects->items[pairs ? 2 * i + 1 : i];
        o->id = pairs ? &objects->items[2 * i] : vmax_dict_get(o->json, "id");
        if (!vmax_is(o->id, VMAX_STRING)) return "scene node without id";
    }
    if (groups) {
        for (i = 0; i < groups->n; ++i)
            if (!vmax_is(vmax_dict_get(&groups->items[i], "id"), VMAX_STRING)) return "scene node without id";
        s->groups = groups->items;
        s->group_count = groups->n;
    }
    if (!(data_first = vmax_first_use(s, "data")) || !(pal_first = vmax_first_use(s, "pal"))) error = "out of memory";
    for (i = 0; i < n && !error; ++i) {
        vmax_scene_object *o = &s->objects[i], *d = &s->objects[data_first[i]];
        if (d == o) error = vmax_scene_contents(c, src, o);
        else {
            o->contents_state = d->contents_state;
            o->contents_error = d->contents_error;
            o->contents = d->contents;
            o->contents.owner = NULL;
        }
        if (error) break;
        if (pal_first[i] == i) error = vmax_read_palette(c, src, vmax_dict_get(o->json, "pal"), &o->palette);
        else o->palette = s->objects[pal_first[i]].palette;
    }
    free(data_first);
    free(pal_first);
    if (error) return error;
    r = vmax_source_read(c, src, (const uint8_t *)"animations.vmaxa", 16, &data, &n, &error);
    if (r < 0) s->animation_error = 1;
    else if (r) {
        if (vmax_json_parse(data, n, c->a, &root) || !vmax_is(root, VMAX_DICT)) s->animation_error = 1;
        else s->animation = root;
    }
    return NULL;
}

static const char *vmax_scene_finish(vmax_ctx *c, vmax_source *src, vmax_scene *out) {
    const char *error = vmax_scene_read(c, src, out);
    if (error) vmax_scene_free(out);
    return error;
}

static const char *vmax_scene_zip(vmax_ctx *c, const uint8_t *data, size_t size, vmax_scene *out) {
    vmax_source src;
    const char *error;
    memset(&src, 0, sizeof src);
    if (size < 4 || memcmp(data, "PK\003\004", 4)) error = "not a scene directory or zip archive";
    else error = vmax_zip_open(c, data, size, &src);
    if (error) {
        vmax_scene_free(out);
        return error;
    }
    return vmax_scene_finish(c, &src, out);
}

static const char *vmax_scene_begin(vmax_scene *out, vmax_ctx *c, size_t max_decoded) {
    memset(out, 0, sizeof *out);
    if (!(c->a = vmax_arena_new())) return "out of memory";
    c->budget = max_decoded;
    c->inflated = 0;
    c->room = max_decoded;
    c->file = VMAX_LIMIT;
    c->history = 0;
    c->scratch = NULL;
    out->owner = c->a;
    return NULL;
}

const char *vmax_scene_read_zip(const uint8_t *data, size_t size, vmax_scene *out) {
    return vmax_scene_read_zip_max(data, size, VMAX_BUDGET, out);
}

const char *vmax_scene_read_zip_max(const uint8_t *data, size_t size, size_t max_decoded, vmax_scene *out) {
    vmax_ctx c;
    uint8_t *copy;
    const char *error = vmax_scene_begin(out, &c, max_decoded);
    if (error) return error;
    if (!(copy = (uint8_t *)vmax_alloc(c.a, size))) {
        vmax_scene_free(out);
        return "out of memory";
    }
    if (size) memcpy(copy, data, size);
    return vmax_scene_zip(&c, copy, size, out);
}

const char *vmax_scene_open(const char *path, vmax_scene *out) {
    return vmax_scene_open_max(path, VMAX_BUDGET, out);
}

const char *vmax_scene_open_max(const char *path, size_t max_decoded, vmax_scene *out) {
    vmax_ctx c;
    size_t size;
    uint8_t *data;
    int r;
    const char *error = vmax_scene_begin(out, &c, max_decoded);
    if (error) return error;
    if ((r = vmax_read_regular(path, max_decoded, &data, &size)) == 1) {
        vmax_source src;
        memset(&src, 0, sizeof src);
        src.dir = path;
        return vmax_scene_finish(&c, &src, out);
    }
    if (r || !vmax_adopt(c.a, data)) {
        vmax_scene_free(out);
        return r == -2 ? vmax_too_large : "cannot read the scene";
    }
    return vmax_scene_zip(&c, data, size, out);
}

void vmax_scene_free(vmax_scene *scene) {
    size_t i;
    if (!scene) return;
    for (i = 0; i < scene->object_count; ++i) vmax_object_free(&scene->objects[i].contents);
    vmax_owner_free(scene->owner);
    memset(scene, 0, sizeof *scene);
}

int vmax_read_file(const char *path, uint8_t **data, size_t *size) {
    int r = vmax_read_regular(path, VMAX_BUDGET, data, size);
    return r < -1 ? -1 : r;
}

/* Scene summary (interop/vectors/README.md): a missing value, or one of the wrong type, prints "-". */

static int vmax_put_text(vmax_buf *b, const vmax_value *s) {
    size_t i;
    if (!vmax_is(s, VMAX_STRING)) return vmax_putc(b, '-');
    for (i = 0; i < s->n; ++i)
        if (!vmax_putc(b, s->s[i] < 0x20 ? '?' : s->s[i])) return 0;
    return 1;
}

static int vmax_put_g(vmax_buf *b, double d) { return d != d ? vmax_printf(b, "nan") : vmax_printf(b, "%.17g", d); }

static int vmax_put_num(vmax_buf *b, const vmax_value *v, const char *otherwise) {
    double d;
    return vmax_number(v, &d) ? vmax_put_g(b, d) : vmax_printf(b, "%s", otherwise);
}

static int vmax_put_nums(vmax_buf *b, const vmax_value *v, size_t n) {
    size_t i;
    double d;
    if (!vmax_is(v, VMAX_ARRAY) || v->n != n) return vmax_putc(b, '-');
    for (i = 0; i < n; ++i)
        if (!vmax_number(&v->items[i], &d)) return vmax_putc(b, '-');
    for (i = 0; i < n; ++i)
        if ((i && !vmax_putc(b, ',')) || (vmax_number(&v->items[i], &d), !vmax_put_g(b, d))) return 0;
    return 1;
}

/* Python's str(int(v)) for a JSON number equal to an integer. */
static int vmax_put_int_text(vmax_buf *b, const vmax_value *v) {
    if (vmax_is(v, VMAX_INT) && v->s) {
        if (v->n == 2 && !memcmp(v->s, "-0", 2)) return vmax_putc(b, '0');
        return vmax_put(b, v->s, v->n);
    }
    if (vmax_is(v, VMAX_REAL) && v->d - v->d == 0) {
        double whole = v->d < 0 ? -v->d : v->d;
        if (whole < 4503599627370496.0 && (double)(int64_t)whole != whole) return vmax_putc(b, '-');
        return v->d == 0 ? vmax_putc(b, '0') : vmax_printf(b, "%.0f", v->d);
    }
    return vmax_putc(b, '-');
}

static void vmax_contents_text(const vmax_scene_object *o, char text[88]) {
    vmax_geometry_hash g;
    char hex[65];
    if (o->contents_state == VMAX_CONTENTS_MESH) strcpy(text, "mesh");
    else if (o->contents_state == VMAX_CONTENTS_MISSING) strcpy(text, "missing");
    else {
        vmax_sha256_init(&g.sha);
        g.count = 0;
        if (o->contents_state == VMAX_CONTENTS_ERROR || vmax_object_voxels(&o->contents, vmax_hash_voxel, &g))
            strcpy(text, "error");
        else {
            vmax_sha256_hex(&g.sha, hex);
            snprintf(text, 88, "%lu %s", (unsigned long)g.count, hex);
        }
    }
}

static int vmax_put_scene_object(vmax_buf *b, size_t i, const vmax_scene_object *o, const char *contents) {
    static const char *const sources[] = {"default", "settings", "settings+png", "png", "picture"};
    const vmax_palette *p = &o->palette;
    const vmax_value *f = o->json, *h = vmax_dict_get(f, "h"), *t_r = vmax_dict_get(f, "t_r"), *materials;
    char hex[65];
    size_t k;
    unsigned long index = (unsigned long)i;
    if (!vmax_printf(b, "object %lu id ", index) || !vmax_put_text(b, o->id) || !vmax_printf(b, " name ") ||
        !vmax_put_text(b, vmax_dict_get(f, "n")) || !vmax_printf(b, " parent ") || !vmax_put_text(b, vmax_dict_get(f, "pid")) ||
        !vmax_printf(b, " data ") || !vmax_put_text(b, vmax_dict_get(f, "data")) || !vmax_printf(b, " pal ") ||
        !vmax_put_text(b, vmax_dict_get(f, "pal")) || !vmax_printf(b, " hist ") || !vmax_put_text(b, vmax_dict_get(f, "hist")) ||
        !vmax_printf(b, " hidden %d\n", vmax_is(h, VMAX_BOOL) && h->u ? 1 : 0))
        return 0;
    if (!vmax_printf(b, "object %lu transform ", index) || !vmax_put_nums(b, vmax_dict_get(f, "t_p"), 3) || !vmax_putc(b, ' ') ||
        !(t_r ? vmax_put_nums(b, t_r, 4) : vmax_printf(b, "euler ") && vmax_put_nums(b, vmax_dict_get(f, "t_a"), 3)) ||
        !vmax_putc(b, ' ') || !vmax_put_nums(b, vmax_dict_get(f, "t_s"), 3) || !vmax_putc(b, '\n'))
        return 0;
    if (!vmax_printf(b, "object %lu contents %s\n", index, contents)) return 0;
    vmax_sha256_of(p->colors, 4 * p->color_count, hex);
    if (!vmax_printf(b, "object %lu palette %s colors %lu %s\n", index, sources[p->source], (unsigned long)p->color_count, hex))
        return 0;
    materials = vmax_dict_get(p->settings, "materials");
    if ((p->source != VMAX_PALETTE_SETTINGS && p->source != VMAX_PALETTE_SETTINGS_PNG) || !vmax_is(materials, VMAX_ARRAY))
        return 1;
    for (k = 0; k < materials->n; ++k) {
        const vmax_value *m = &materials->items[k], *sh = vmax_dict_get(m, "sh"), *md = vmax_dict_get(m, "md");
        double d;
        int medium = vmax_number(vmax_dict_get(md, "t"), &d) && vmax_number(vmax_dict_get(md, "i"), &d) &&
                     vmax_number(vmax_dict_get(md, "a"), &d);
        if (m->type != VMAX_DICT) continue;
        if (!vmax_printf(b, "object %lu material ", index) || !vmax_put_text(b, vmax_dict_get(m, "mi")) ||
            !vmax_printf(b, " sic ") || !vmax_put_num(b, vmax_dict_get(m, "sic"), "-") || !vmax_printf(b, " mc ") ||
            !vmax_put_num(b, vmax_dict_get(m, "mc"), "-") || !vmax_printf(b, " rc ") ||
            !vmax_put_num(b, vmax_dict_get(m, "rc"), "-") ||
            !vmax_printf(b, " shadows %d medium ", vmax_is(sh, VMAX_BOOL) && !sh->u ? 0 : 1))
            return 0;
        if (medium) {
            if (!vmax_put_num(b, vmax_dict_get(md, "t"), "") || !vmax_putc(b, ',') || !vmax_put_num(b, vmax_dict_get(md, "i"), "") ||
                !vmax_putc(b, ',') || !vmax_put_num(b, vmax_dict_get(md, "a"), ""))
                return 0;
        } else if (!vmax_printf(b, "none")) return 0;
        if (!vmax_printf(b, " name ") || !vmax_put_text(b, vmax_dict_get(m, "nm")) || !vmax_putc(b, '\n')) return 0;
    }
    return 1;
}

static size_t vmax_list_n(const vmax_value *v) { return vmax_is(v, VMAX_ARRAY) ? v->n : 0; }

static int vmax_put_key(vmax_buf *b, size_t c, size_t t, size_t k, const vmax_value *key) {
    const vmax_value *value = vmax_dict_get(key, "value"), *kind = vmax_dict_get(value, "kind"), *body;
    body = vmax_is(kind, VMAX_STRING) ? vmax_dict_find(value, kind->s, kind->n) : NULL;
    if (!vmax_printf(b, "key %lu %lu %lu time ", (unsigned long)c, (unsigned long)t, (unsigned long)k) ||
        !vmax_put_num(b, vmax_dict_get(key, "time"), "-") || !vmax_printf(b, " interpolation ") ||
        !vmax_put_text(b, vmax_dict_get(key, "interpolation")) || !vmax_printf(b, " value ") || !vmax_put_text(b, kind) ||
        !vmax_putc(b, ' '))
        return 0;
    if ((vmax_text_is(kind, "vector3") || vmax_text_is(kind, "quaternion")) && vmax_is(body, VMAX_DICT)) {
        static const char *const axes[4] = {"x", "y", "z", "w"};
        size_t i, n = vmax_text_is(kind, "vector3") ? 3 : 4;
        for (i = 0; i < n; ++i)
            if ((i && !vmax_putc(b, ',')) || !vmax_put_num(b, vmax_dict_get(body, axes[i]), "-")) return 0;
    } else if (vmax_text_is(kind, "scalar")) {
        if (!vmax_put_num(b, body, "-")) return 0;
    } else if (vmax_text_is(kind, "boolean") && vmax_is(body, VMAX_BOOL)) {
        if (!vmax_printf(b, body->u ? "true" : "false")) return 0;
    } else if (!vmax_putc(b, '-')) return 0;
    return vmax_putc(b, '\n');
}

static int vmax_put_animation(vmax_buf *b, const vmax_scene *s) {
    const vmax_value *a = s->animation, *clips = vmax_dict_get(a, "clips"), *plays = vmax_dict_get(a, "scene_composition");
    size_t c, t, k;
    if (s->animation_error) return vmax_printf(b, "animation error\n");
    if (!a) return vmax_printf(b, "animation none\n");
    if (!vmax_printf(b, "animation ") || !vmax_put_int_text(b, vmax_dict_get(a, "format_version")) ||
        !vmax_printf(b, " clips %lu plays %lu\n", (unsigned long)vmax_list_n(clips), (unsigned long)vmax_list_n(plays)))
        return 0;
    for (c = 0; c < vmax_list_n(clips); ++c) {
        const vmax_value *clip = &clips->items[c], *tracks = vmax_dict_get(clip, "tracks"), *markers = vmax_dict_get(clip, "markers");
        if (!vmax_printf(b, "clip %lu id ", (unsigned long)c) || !vmax_put_text(b, vmax_dict_get(clip, "id")) ||
            !vmax_printf(b, " name ") || !vmax_put_text(b, vmax_dict_get(clip, "name")) || !vmax_printf(b, " duration ") ||
            !vmax_put_num(b, vmax_dict_get(clip, "duration"), "-") || !vmax_printf(b, " fps ") ||
            !vmax_put_num(b, vmax_dict_get(clip, "frameRate"), "-") || !vmax_printf(b, " loop ") ||
            !vmax_put_text(b, vmax_dict_get(clip, "loopMode")) ||
            !vmax_printf(b, " tracks %lu markers %lu\n", (unsigned long)vmax_list_n(tracks), (unsigned long)vmax_list_n(markers)))
            return 0;
        for (t = 0; t < vmax_list_n(tracks); ++t) {
            const vmax_value *track = &tracks->items[t], *keys = vmax_dict_get(track, "keyframes");
            if (!vmax_printf(b, "track %lu %lu id ", (unsigned long)c, (unsigned long)t) ||
                !vmax_put_text(b, vmax_dict_get(track, "id")) || !vmax_printf(b, " target ") ||
                !vmax_put_text(b, vmax_dict_get(track, "targetID")) || !vmax_printf(b, " channel ") ||
                !vmax_put_text(b, vmax_dict_get(track, "channel")) || !vmax_printf(b, " keys %lu\n", (unsigned long)vmax_list_n(keys)))
                return 0;
            for (k = 0; k < vmax_list_n(keys); ++k)
                if (!vmax_put_key(b, c, t, k, &keys->items[k])) return 0;
        }
        for (t = 0; t < vmax_list_n(markers); ++t) {
            const vmax_value *m = &markers->items[t];
            if (!vmax_printf(b, "marker %lu %lu time ", (unsigned long)c, (unsigned long)t) ||
                !vmax_put_num(b, vmax_dict_get(m, "time"), "-") || !vmax_printf(b, " name ") ||
                !vmax_put_text(b, vmax_dict_get(m, "name")) || !vmax_printf(b, " color ") ||
                !vmax_put_int_text(b, vmax_dict_get(m, "color")) || !vmax_putc(b, '\n'))
                return 0;
        }
    }
    for (c = 0; c < vmax_list_n(plays); ++c) {
        const vmax_value *p = &plays->items[c];
        if (!vmax_printf(b, "play %lu element ", (unsigned long)c) || !vmax_put_text(b, vmax_dict_get(p, "element_id")) ||
            !vmax_printf(b, " clip ") || !vmax_put_text(b, vmax_dict_get(p, "clip_id")) || !vmax_printf(b, " start ") ||
            !vmax_put_num(b, vmax_dict_get(p, "start_time"), "0") || !vmax_printf(b, " speed ") ||
            !vmax_put_num(b, vmax_dict_get(p, "playback_speed"), "1") || !vmax_printf(b, " repeat ") ||
            !vmax_put_int_text(b, vmax_dict_get(p, "repeat_count")) || !vmax_putc(b, '\n'))
            return 0;
    }
    return 1;
}

const char *vmax_scene_summary(const vmax_scene *s, char **text, size_t *size) {
    vmax_buf b = {0, 0, 0};
    size_t i, *first = vmax_first_use(s, "data");
    char (*contents)[88] = (char (*)[88])malloc((s->object_count ? s->object_count : 1) * sizeof *contents);
    int ok = first && contents && vmax_printf(&b, "scene %lld objects %lu groups %lu\n", (long long)s->version,
                                              (unsigned long)s->object_count, (unsigned long)s->group_count);
    *text = NULL;
    for (i = 0; i < s->group_count && ok; ++i) {
        const vmax_value *g = &s->groups[i], *type = vmax_dict_get(g, "groupType");
        ok = vmax_printf(&b, "group %lu id ", (unsigned long)i) && vmax_put_text(&b, vmax_dict_get(g, "id")) &&
             vmax_printf(&b, " name ") && vmax_put_text(&b, vmax_dict_get(g, "name")) && vmax_printf(&b, " parent ") &&
             vmax_put_text(&b, vmax_dict_get(g, "pid")) &&
             vmax_printf(&b, " type %s\n", vmax_text_is(type, "geometry") ? "geometry" : vmax_text_is(type, "bone") ? "bone" : "group");
    }
    for (i = 0; i < s->object_count && ok; ++i) {
        if (first[i] == i) vmax_contents_text(&s->objects[i], contents[i]);
        else memcpy(contents[i], contents[first[i]], sizeof *contents);
        ok = vmax_put_scene_object(&b, i, &s->objects[i], contents[i]);
    }
    free(first);
    free(contents);
    ok = ok && vmax_put_animation(&b, s) && vmax_putc(&b, 0);
    if (!ok) {
        free(b.p);
        return "out of memory";
    }
    *text = (char *)b.p;
    if (size) *size = b.n - 1;
    return NULL;
}


/* Writing object files (docs/writing.md): a port of the Python reference writer, function by function. */

/* lstat needs POSIX.1-2001; a strict C99 build on glibc has only stat, which follows a link at path. */
#if defined(__APPLE__) || (defined(_POSIX_C_SOURCE) && _POSIX_C_SOURCE >= 200112L)
#define VMAX_LEXISTS(path, st) (!lstat(path, st))
#else
#define VMAX_LEXISTS(path, st) (!stat(path, st))
#endif

int vmax_write_file(const char *path, const uint8_t *data, size_t size) {
    size_t n = strlen(path), base = n;
    char *temp;
    int ok, exists;
#ifdef VMAX_POSIX
    struct stat st;
    size_t done = 0;
    unsigned attempt;
    int f = -1;
    while (base && path[base - 1] != '/') --base;
    if (base == n || VMAX_LEXISTS(path, &st)) return 1;
    if (!(temp = (char *)malloc(n + 48))) return -1;
    for (attempt = 0; attempt < 100 && f < 0; ++attempt) {
        snprintf(temp, n + 48, "%.*s.%s.%ld.%u", (int)base, path, path + base, (long)getpid(), attempt);
        f = open(temp, O_WRONLY | O_CREAT | O_EXCL, 0666);
    }
    if (f < 0) {
        free(temp);
        return 1;
    }
    while (done < size) {
        size_t step = size - done < 65536 ? size - done : 65536;
        long got = (long)write(f, data + done, step);
        if (got <= 0) break;
        done += (size_t)got;
    }
    ok = !close(f) && done == size;
    exists = VMAX_LEXISTS(path, &st);
#else
    FILE *f = fopen(path, "rb");
    (void)base;
    if (f) {
        fclose(f);
        return 1;
    }
    if (!(temp = (char *)malloc(n + 6))) return -1;
    snprintf(temp, n + 6, "%s.part", path);
    if (!(f = fopen(temp, "wb"))) {
        free(temp);
        return 1;
    }
    ok = fwrite(data, 1, size, f) == size;
    ok = !fclose(f) && ok;
    exists = (f = fopen(path, "rb")) != NULL;
    if (f) fclose(f);
#endif
    if (ok && !exists && !rename(temp, path)) {
        free(temp);
        return 0;
    }
    remove(temp);
    free(temp);
    return exists ? 1 : -1;
}

static const char vmax_out_of_memory[] = "out of memory";

#define VMAX_L_MAX 315
#define VMAX_M_MAX 2359
#define VMAX_D_MAX 262139
#define VMAX_MAX_MATCH (100 * VMAX_M_MAX)

static int vmax_ctz64(uint64_t v) {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_ctzll(v);
#else
    int n = 0;
    while (!(v & 1)) {
        v >>= 1;
        ++n;
    }
    return n;
#endif
}

static int vmax_bit_length(uint32_t v) {
    int n = 0;
    while (v) {
        v >>= 1;
        ++n;
    }
    return n;
}

/* Bytes equal at a and b from length on, compared 8 at a time while fewer than limit are known; can pass limit by 7. */
static size_t vmax_match_length(const uint8_t *a, const uint8_t *b, size_t length, size_t limit) {
    while (length < limit) {
        uint64_t x = vmax_le64(a + length) ^ vmax_le64(b + length);
        if (x) return length + (size_t)(vmax_ctz64(x) >> 3);
        length += 8;
    }
    return length;
}

static unsigned vmax_same4(const uint8_t *src, size_t i, size_t j) {
    uint32_t x = vmax_le32(src + i) ^ vmax_le32(src + j);
    return x ? (unsigned)vmax_ctz64(x) >> 3 : 4;
}

/* _normalize */
static void vmax_normalize(int states, const uint32_t *counts, int symbols, uint16_t *freq) {
    uint32_t total = 0, step;
    int i, shift = 31 - vmax_bit_length((uint32_t)states), remaining = states, top = 0, top_symbol = 0, overrun;
    for (i = 0; i < symbols; ++i) total += counts[i];
    step = total ? (UINT32_C(1) << 31) / total : 0;
    for (i = 0; i < symbols; ++i) {
        int f = (int)(((((uint64_t)counts[i] * step) >> shift) + 1) >> 1);
        if (!f && counts[i]) f = 1;
        freq[i] = (uint16_t)f;
        remaining -= f;
        if (f > top) top = f, top_symbol = i;
    }
    if (-remaining < (top >> 2)) {
        freq[top_symbol] = (uint16_t)(freq[top_symbol] + remaining);
        return;
    }
    overrun = -remaining;
    for (shift = 3; overrun; --shift)
        for (i = 0; i < symbols; ++i)
            if (freq[i] > 1) {
                int n = (freq[i] - 1) >> (shift > 0 ? shift : 0);
                if (n > overrun) n = overrun;
                freq[i] = (uint16_t)(freq[i] - n);
                overrun -= n;
                if (!overrun) break;
            }
}

typedef struct { int32_t s0, k, delta0, delta1; } vmax_fse_code;

/* _encoder_table */
static void vmax_fse_encoder(int states, const uint16_t *freq, int symbols, vmax_fse_code *t) {
    int width = vmax_bit_length((uint32_t)states), offset = 0, i;
    for (i = 0; i < symbols; ++i) {
        int f = freq[i], k;
        if (!f) continue;
        k = width - vmax_bit_length((uint32_t)f);
        t[i].s0 = (f << k) - states;
        t[i].k = k;
        t[i].delta0 = offset - f + (states >> k);
        t[i].delta1 = k ? offset - f + (states >> (k - 1)) : 0;
        offset += f;
    }
}

/* _BitsOut, writing into room the caller reserved */
typedef struct { uint8_t *p; uint64_t accum; int count; } vmax_bits_out;

static void vmax_bits_push(vmax_bits_out *b, int n, uint64_t bits) {
    b->accum |= bits << b->count;
    b->count += n;
}

static uint32_t vmax_bits_encode(vmax_bits_out *b, uint32_t state, const vmax_fse_code *e) {
    int hi = (int32_t)state >= e->s0, n = hi ? e->k : e->k - 1;
    vmax_bits_push(b, n, state & ((UINT32_C(1) << n) - 1));
    return (uint32_t)((hi ? e->delta0 : e->delta1) + (int32_t)(state >> n));
}

static void vmax_bits_flush(vmax_bits_out *b) {
    int n = b->count >> 3, i;
    for (i = 0; i < n; ++i) *b->p++ = (uint8_t)(b->accum >> (8 * i));
    b->accum = n ? b->accum >> (8 * n) : b->accum;
    b->count -= 8 * n;
}

static int vmax_bits_finish(vmax_bits_out *b) {
    int n = (b->count + 7) >> 3, i;
    for (i = 0; i < n; ++i) *b->p++ = (uint8_t)(b->accum >> (8 * i));
    b->accum = 0;
    b->count -= 8 * n;
    return b->count;
}

static void vmax_freq_bits(int value, int *n, uint32_t *bits) {
    static const uint8_t small[8][2] = {{2, 0}, {2, 2}, {3, 1}, {3, 5}, {5, 3}, {5, 11}, {5, 19}, {5, 27}};
    if (value < 8) *n = small[value][0], *bits = small[value][1];
    else if (value < 24) *n = 8, *bits = (uint32_t)(7 + ((value - 8) << 4));
    else *n = 14, *bits = (uint32_t)(((value - 24) << 4) + 15);
}

static int vmax_d_symbol(uint32_t value) {
    int lo = 0, hi = 63;
    while (lo < hi) {
        int mid = (lo + hi + 1) >> 1;
        if ((uint32_t)vmax_d_base_value[mid] <= value) lo = mid;
        else hi = mid - 1;
    }
    return lo;
}

/* The L or M symbol of a value: the base values of both start 0 to 15. */
static int vmax_lm_symbol(const int32_t *base, uint32_t value) {
    int s = 19;
    if (value < 16) return (int)value;
    while ((uint32_t)base[s] > value) --s;
    return s;
}

/* _LZFSEEncoder */
typedef struct {
    const uint8_t *src;
    vmax_buf *out;
    size_t literal, pend_pos, pend_ref, pend_len, matches, literals;
    uint32_t l[VMAX_LZFSE_MATCHES_PER_BLOCK], m[VMAX_LZFSE_MATCHES_PER_BLOCK], d[VMAX_LZFSE_MATCHES_PER_BLOCK];
    uint8_t lit[VMAX_LZFSE_LITERALS_PER_BLOCK + 4];
    int32_t positions[4 << 14];
    uint32_t values[4 << 14];
} vmax_lzfse_writer;

static int vmax_push_lmd(vmax_lzfse_writer *w, size_t L, size_t M, size_t D) {
    if (w->matches + 9 > VMAX_LZFSE_MATCHES_PER_BLOCK || w->literals + L + 16 > VMAX_LZFSE_LITERALS_PER_BLOCK) return 0;
    w->l[w->matches] = (uint32_t)L;
    w->m[w->matches] = (uint32_t)M;
    w->d[w->matches++] = (uint32_t)D;
    memcpy(w->lit + w->literals, w->src + w->literal, L);
    w->literals += L;
    w->literal += L + M;
    return 1;
}

static int vmax_push_match(vmax_lzfse_writer *w, size_t pos, size_t ref, size_t length) {
    size_t matches = w->matches, literals = w->literals, literal = w->literal;
    size_t L = pos - w->literal, M = length, D = pos - ref;
    int ok = 1;
    while (ok && L > VMAX_L_MAX) {
        ok = vmax_push_lmd(w, VMAX_L_MAX, 0, 1);
        L -= VMAX_L_MAX;
    }
    while (ok && M > VMAX_M_MAX) {
        ok = vmax_push_lmd(w, L, VMAX_M_MAX, D);
        L = 0;
        M -= VMAX_M_MAX;
    }
    if (ok && (L || M)) ok = vmax_push_lmd(w, L, M, D);
    if (!ok) {
        w->matches = matches;
        w->literals = literals;
        w->literal = literal;
    }
    return ok;
}

static int vmax_lzfse_write_block(vmax_lzfse_writer *w) {
    uint32_t l_counts[20], m_counts[20], d_counts[64], literal_counts[256], raw = 0, previous = 0;
    uint16_t l_freq[20], m_freq[20], d_freq[64], literal_freq[256];
    vmax_fse_code l_code[20], m_code[20], d_code[64], literal_code[256];
    uint32_t states[4] = {0, 0, 0, 0}, l_state = 0, m_state = 0, d_state = 0;
    size_t i, n = w->literals, padded = (n + 3) & ~(size_t)3, at, table, literal_at, lmd_at;
    uint64_t accum = 0, v0, v1, v2;
    int count = 0, literal_bits, lmd_bits, k;
    vmax_bits_out bits;
    uint8_t *p;
    if (!w->literals && !w->matches) return 1;
    memset(w->lit + n, 0, padded - n);
    memset(l_counts, 0, sizeof l_counts);
    memset(m_counts, 0, sizeof m_counts);
    memset(d_counts, 0, sizeof d_counts);
    memset(literal_counts, 0, sizeof literal_counts);
    for (i = 0; i < w->matches; ++i) {
        raw += w->l[i] + w->m[i];
        if (w->d[i] == previous) w->d[i] = 0;
        else previous = w->d[i];
        ++l_counts[vmax_lm_symbol(vmax_l_base_value, w->l[i])];
        ++m_counts[vmax_lm_symbol(vmax_m_base_value, w->m[i])];
        ++d_counts[vmax_d_symbol(w->d[i])];
    }
    for (i = 0; i < padded; ++i) ++literal_counts[w->lit[i]];
    vmax_normalize(64, l_counts, 20, l_freq);
    vmax_normalize(64, m_counts, 20, m_freq);
    vmax_normalize(256, d_counts, 64, d_freq);
    vmax_normalize(1024, literal_counts, 256, literal_freq);
    if (!vmax_reserve(w->out, 32 + 720 + padded * 10 / 8 + 16 + w->matches * 8 + 24)) return 0;
    at = w->out->n;
    p = w->out->p + at + 32;
    for (i = 0; i < 360; ++i) {
        int nbits;
        uint32_t value;
        vmax_freq_bits(i < 20 ? l_freq[i] : i < 40 ? m_freq[i - 20] : i < 104 ? d_freq[i - 40] : literal_freq[i - 104],
                       &nbits, &value);
        accum |= (uint64_t)value << count;
        for (count += nbits; count >= 8; count -= 8, accum >>= 8) *p++ = (uint8_t)accum;
    }
    if (count) *p++ = (uint8_t)accum;
    table = (size_t)(p - (w->out->p + at + 32));
    vmax_fse_encoder(64, l_freq, 20, l_code);
    vmax_fse_encoder(64, m_freq, 20, m_code);
    vmax_fse_encoder(256, d_freq, 64, d_code);
    vmax_fse_encoder(1024, literal_freq, 256, literal_code);
    bits.p = p;
    bits.accum = 0;
    bits.count = 0;
    literal_at = (size_t)(p - w->out->p);
    for (i = padded; i >= 4; i -= 4) {
        for (k = 3; k >= 0; --k) states[k] = vmax_bits_encode(&bits, states[k], &literal_code[w->lit[i - 4 + (size_t)k]]);
        vmax_bits_flush(&bits);
    }
    literal_bits = vmax_bits_finish(&bits);
    lmd_at = (size_t)(bits.p - w->out->p);
    memset(bits.p, 0, 8);
    bits.p += 8;
    bits.count = 0;
    for (i = w->matches; i-- > 0;) {
        int s = vmax_d_symbol(w->d[i]);
        vmax_bits_push(&bits, vmax_d_extra_bits[s], w->d[i] - (uint32_t)vmax_d_base_value[s]);
        d_state = vmax_bits_encode(&bits, d_state, &d_code[s]);
        s = vmax_lm_symbol(vmax_m_base_value, w->m[i]);
        vmax_bits_push(&bits, vmax_m_extra_bits[s], w->m[i] - (uint32_t)vmax_m_base_value[s]);
        m_state = vmax_bits_encode(&bits, m_state, &m_code[s]);
        s = vmax_lm_symbol(vmax_l_base_value, w->l[i]);
        vmax_bits_push(&bits, vmax_l_extra_bits[s], w->l[i] - (uint32_t)vmax_l_base_value[s]);
        l_state = vmax_bits_encode(&bits, l_state, &l_code[s]);
        vmax_bits_flush(&bits);
    }
    lmd_bits = vmax_bits_finish(&bits);
    v0 = (uint64_t)padded | (uint64_t)(lmd_at - literal_at) << 20 | (uint64_t)w->matches << 40 |
         (uint64_t)(7 + literal_bits) << 60;
    v1 = (uint64_t)states[0] | (uint64_t)states[1] << 10 | (uint64_t)states[2] << 20 | (uint64_t)states[3] << 30 |
         (uint64_t)((size_t)(bits.p - w->out->p) - lmd_at) << 40 | (uint64_t)(7 + lmd_bits) << 60;
    v2 = (uint64_t)(32 + table) | (uint64_t)l_state << 32 | (uint64_t)m_state << 42 | (uint64_t)d_state << 52;
    p = w->out->p + at;
    memcpy(p, "bvx2", 4);
    for (i = 0; i < 4; ++i) p[4 + i] = (uint8_t)(raw >> (8 * i));
    for (i = 0; i < 8; ++i) {
        p[8 + i] = (uint8_t)(v0 >> (8 * i));
        p[16 + i] = (uint8_t)(v1 >> (8 * i));
        p[24 + i] = (uint8_t)(v2 >> (8 * i));
    }
    w->out->n = (size_t)(bits.p - w->out->p);
    w->matches = w->literals = 0;
    return 1;
}

static int vmax_lzfse_backend(vmax_lzfse_writer *w, size_t pos, size_t ref, size_t length) {
    if (vmax_push_match(w, pos, ref, length)) return 1;
    return vmax_lzfse_write_block(w) && vmax_push_match(w, pos, ref, length);
}

/* _lzfse_passes: with stream, as compression_stream holds 768 KiB of input, a pass that more input follows stops 400
 * bytes before the end of what it holds, keeps the 256 KiB before that point and refills. */
static int vmax_lzfse_stream(vmax_lzfse_writer *w, size_t end, int stream) {
    const uint8_t *src = w->src;
    size_t pos = 0, k, origin = 0, fill = stream && end > (size_t)3 << 18 ? (size_t)3 << 18 : end, stop;
    for (k = 0; k < 4 << 14; ++k) {
        w->positions[k] = -4 * VMAX_D_MAX;
        w->values[k] = 0;
    }
    for (;;) {
    for (stop = fill < end ? fill - 400 : end - 8; pos < stop; ++pos) {
        uint32_t x = vmax_le32(src + pos);
        int32_t *P = w->positions + 4 * (size_t)((uint32_t)(x * UINT32_C(2654435761)) >> 18);
        uint32_t *V = w->values + (P - w->positions);
        if (pos >= w->literal) {
            size_t best = 0, best_ref = 0;
            for (k = 0; k < 4; ++k) {
                size_t length;
                if (V[k] != x || (int64_t)P[k] + VMAX_D_MAX < (int64_t)pos) continue;
                length = vmax_match_length(src + P[k], src + pos, 4, fill - pos - 8);
                if (length > best) best = length, best_ref = (size_t)P[k];
            }
            if (!best) {
                if (pos - w->literal > 3 * VMAX_L_MAX) {
                    if (w->pend_len) {
                        if (!vmax_lzfse_backend(w, w->pend_pos, w->pend_ref, w->pend_len)) return 0;
                        w->pend_len = 0;
                    } else if (!vmax_lzfse_backend(w, w->literal + VMAX_L_MAX, w->literal + VMAX_L_MAX - 1, 0))
                        return 0;
                }
            } else {
                size_t start = pos, ref = best_ref, length;
                if (best > VMAX_MAX_MATCH) best = VMAX_MAX_MATCH;
                while (start > w->literal && ref > origin && src[ref - 1] == src[start - 1]) --start, --ref;
                length = best + pos - start;
                if (length >= 40) {
                    if (!vmax_lzfse_backend(w, start, ref, length)) return 0;
                    w->pend_len = 0;
                } else if (!w->pend_len) {
                    w->pend_pos = start, w->pend_ref = ref, w->pend_len = length;
                } else if (w->pend_pos + w->pend_len <= start) {
                    if (!vmax_lzfse_backend(w, w->pend_pos, w->pend_ref, w->pend_len)) return 0;
                    w->pend_pos = start, w->pend_ref = ref, w->pend_len = length;
                } else {
                    if (length > w->pend_len ? !vmax_lzfse_backend(w, start, ref, length)
                                             : !vmax_lzfse_backend(w, w->pend_pos, w->pend_ref, w->pend_len))
                        return 0;
                    w->pend_len = 0;
                }
            }
        }
        P[3] = P[2], P[2] = P[1], P[1] = P[0], P[0] = (int32_t)pos;
        V[3] = V[2], V[2] = V[1], V[1] = V[0], V[0] = x;
    }
    if (fill == end) break;
    origin = fill - 400 - ((size_t)1 << 18);
    fill = end - origin > (size_t)3 << 18 ? origin + ((size_t)3 << 18) : end;
    }
    if (w->pend_len && !vmax_lzfse_backend(w, w->pend_pos, w->pend_ref, w->pend_len)) return 0;
    if (end > w->literal && !vmax_lzfse_backend(w, end, end - 1, 0)) return 0;
    return vmax_lzfse_write_block(w) && vmax_put(w->out, "bvx$", 4);
}

/* _lzvn_match: a candidate match, extended forward 4 bytes at a time and back over equal bytes. */
typedef struct { size_t m, m_end, M, D; long K; } vmax_lzvn_match;

static int vmax_lzvn_candidate(const uint8_t *src, size_t end, size_t l_begin, size_t m0, size_t m, unsigned n,
                               vmax_lzvn_match *c) {
    size_t D, m_end;
    if (n < 3 || m0 >= m || m - m0 > 0xffff) return 0;
    D = m - m0;
    m_end = m + n;
    while (n == 4 && m_end + 4 < end) {
        n = vmax_same4(src, m_end, m_end - D);
        m_end += n;
    }
    while (m0 > 0 && m > l_begin && src[m - 1] == src[m0 - 1]) --m0, --m;
    c->m = m;
    c->m_end = m_end;
    c->M = m_end - m;
    c->D = D;
    c->K = (long)c->M - (D < 0x600 ? 2 : 3);
    return 1;
}

static int vmax_lzvn_better(const vmax_lzvn_match *best, int have, const vmax_lzvn_match *c) {
    return !have || c->K > best->K || (c->K == best->K && c->m_end > best->m_end + 1);
}

static void vmax_lzvn_put(vmax_buf *out, int *ok, const void *p, size_t n) {
    if (*ok) *ok = vmax_put(out, p, n);
}

static void vmax_lzvn_literals(vmax_buf *out, int *ok, const uint8_t *src, size_t p, size_t L) {
    uint8_t op[2];
    while (L > 15) {
        size_t x = L < 271 ? L : 271;
        op[0] = 0xe0;
        op[1] = (uint8_t)(x - 16);
        vmax_lzvn_put(out, ok, op, 2);
        vmax_lzvn_put(out, ok, src + p, x);
        p += x;
        L -= x;
    }
    if (L) {
        op[0] = (uint8_t)(0xe0 + L);
        vmax_lzvn_put(out, ok, op, 1);
        vmax_lzvn_put(out, ok, src + p, L);
    }
}

static void vmax_lzvn_emit(vmax_buf *out, int *ok, const uint8_t *src, size_t p, size_t L, size_t M, size_t D,
                           size_t previous) {
    uint8_t op[3];
    size_t x;
    while (L > 15) {
        x = L < 271 ? L : 271;
        op[0] = 0xe0;
        op[1] = (uint8_t)(x - 16);
        vmax_lzvn_put(out, ok, op, 2);
        vmax_lzvn_put(out, ok, src + p, x);
        p += x;
        L -= x;
    }
    if (L > 3) {
        op[0] = (uint8_t)(0xe0 + L);
        vmax_lzvn_put(out, ok, op, 1);
        vmax_lzvn_put(out, ok, src + p, L);
        p += L;
        L = 0;
    }
    x = M < 10 - 2 * L ? M : 10 - 2 * L;
    M -= x;
    x -= 3;
    if (D == previous) {
        op[0] = (uint8_t)(L == 0 ? 0xf0 + x + 3 : (L << 6) + (x << 3) + 6);
        vmax_lzvn_put(out, ok, op, 1);
    } else if (D < 1536) {
        op[0] = (uint8_t)((D >> 8) + (L << 6) + (x << 3));
        op[1] = (uint8_t)(D & 255);
        vmax_lzvn_put(out, ok, op, 2);
    } else if (D >= 1 << 14 || M == 0 || x + 3 + M > 34) {
        op[0] = (uint8_t)((L << 6) + (x << 3) + 7);
        op[1] = (uint8_t)(D & 255);
        op[2] = (uint8_t)(D >> 8);
        vmax_lzvn_put(out, ok, op, 3);
    } else {
        size_t word;
        x += M;
        M = 0;
        word = D << 2 | (x & 3);
        op[0] = (uint8_t)(0xa0 + (x >> 2) + (L << 3));
        op[1] = (uint8_t)(word & 255);
        op[2] = (uint8_t)(word >> 8);
        vmax_lzvn_put(out, ok, op, 3);
    }
    vmax_lzvn_put(out, ok, src + p, L);
    while (M > 15) {
        x = M < 271 ? M : 271;
        op[0] = 0xf0;
        op[1] = (uint8_t)(x - 16);
        vmax_lzvn_put(out, ok, op, 2);
        M -= x;
    }
    if (M) {
        op[0] = (uint8_t)(0xf0 + M);
        vmax_lzvn_put(out, ok, op, 1);
    }
}

/* _lzvn_encode */
static int vmax_lzvn_encode(const uint8_t *src, size_t end, vmax_buf *out) {
    size_t literal = 0, previous = 0, cur, k;
    vmax_lzvn_match pending, incoming, c;
    int have_pending = 0, ok = 1;
    memset(&pending, 0, sizeof pending);
    memset(&incoming, 0, sizeof incoming);
    if (end >= 8) {
        int32_t *indices = (int32_t *)malloc((4 << 16) * sizeof *indices);
        uint32_t *values = (uint32_t *)malloc((4 << 16) * sizeof *values), v = vmax_le32(src);
        if (!indices || !values) {
            free(indices);
            free(values);
            return 0;
        }
        for (k = 0; k < 4 << 16; ++k) {
            indices[k] = 0;
            values[k] = v;
        }
        for (cur = 0; cur + 8 < end && ok; ++cur) {
            uint32_t vi = vmax_le32(src + cur);
            size_t h = 4 * (size_t)((((vi & 0xffffff) * UINT32_C(4161)) >> 10) & 0xffff);
            int32_t *E = indices + h;
            uint32_t *V = values + h;
            if (cur >= literal) {
                int have = 0;
                for (k = 0; k < 4; ++k) {
                    uint32_t diff = V[k] ^ vi;
                    unsigned n = diff ? (unsigned)vmax_ctz64(diff) >> 3 : 4;
                    if (vmax_lzvn_candidate(src, end, literal, (size_t)E[k], cur, n, &c) &&
                        vmax_lzvn_better(&incoming, have, &c))
                        incoming = c, have = 1;
                }
                if (previous && vmax_lzvn_candidate(src, end, literal, cur - previous, cur,
                                                    vmax_same4(src, cur, cur - previous), &c)) {
                    c.K = (long)c.M - 1;
                    if (vmax_lzvn_better(&incoming, have, &c)) incoming = c, have = 1;
                }
                if (!have) {
                    if (cur - literal >= 400) {
                        if (have_pending) {
                            vmax_lzvn_emit(out, &ok, src, literal, pending.m - literal, pending.M, pending.D, previous);
                            previous = pending.D;
                            literal = pending.m_end;
                            have_pending = 0;
                        } else {
                            vmax_lzvn_literals(out, &ok, src, literal, 271);
                            literal += 271;
                        }
                    }
                } else if (!have_pending) {
                    pending = incoming;
                    have_pending = 1;
                } else if (pending.m_end <= incoming.m) {
                    vmax_lzvn_emit(out, &ok, src, literal, pending.m - literal, pending.M, pending.D, previous);
                    previous = pending.D;
                    literal = pending.m_end;
                    pending = incoming;
                } else {
                    if (incoming.K > pending.K) pending = incoming;
                    vmax_lzvn_emit(out, &ok, src, literal, pending.m - literal, pending.M, pending.D, previous);
                    previous = pending.D;
                    literal = pending.m_end;
                    have_pending = 0;
                }
            }
            E[3] = E[2], E[2] = E[1], E[1] = E[0], E[0] = (int32_t)cur;
            V[3] = V[2], V[2] = V[1], V[1] = V[0], V[0] = vi;
        }
        free(indices);
        free(values);
    }
    vmax_lzvn_literals(out, &ok, src, literal, end - literal);
    vmax_lzvn_put(out, &ok, "\x06\0\0\0\0\0\0\0", 8);
    return ok;
}

static void vmax_put_le32_at(uint8_t *p, uint32_t v) {
    unsigned i;
    for (i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i));
}

/* lzfse_encode: Apple's compression_encode_buffer output, appended to out. */
/* stream: as compression_stream encodes, which differs from compression_encode_buffer past 768 KiB. */
static const char *vmax_lzfse_encode(const uint8_t *src, size_t n, vmax_buf *out, int stream) {
    size_t start = out->n;
    uint8_t head[12];
    if (n > VMAX_LIMIT) return "record exceeds 1 GiB";
    if (n >= 4096) {
        vmax_lzfse_writer *w = (vmax_lzfse_writer *)malloc(sizeof *w);
        int ok;
        if (!w) return vmax_out_of_memory;
        w->src = src;
        w->out = out;
        w->literal = w->pend_pos = w->pend_ref = w->pend_len = w->matches = w->literals = 0;
        ok = vmax_lzfse_stream(w, n, stream);
        free(w);
        return ok ? NULL : vmax_out_of_memory;
    }
    if (n >= 8) {
        if (!vmax_put(out, "bvxn\0\0\0\0\0\0\0\0", 12) || !vmax_lzvn_encode(src, n, out)) return vmax_out_of_memory;
        if (out->n - start - 12 < n) {
            vmax_put_le32_at(out->p + start + 4, (uint32_t)n);
            vmax_put_le32_at(out->p + start + 8, (uint32_t)(out->n - start - 12));
            return vmax_put(out, "bvx$", 4) ? NULL : vmax_out_of_memory;
        }
        out->n = start;
    }
    memcpy(head, "bvx-", 4);
    vmax_put_le32_at(head + 4, (uint32_t)n);
    return vmax_put(out, head, 8) && vmax_put(out, src, n) && vmax_put(out, "bvx$", 4) ? NULL : vmax_out_of_memory;
}

static int vmax_lz4_count(vmax_buf *out, size_t rest) {
    uint8_t ff[64];
    memset(ff, 255, sizeof ff);
    for (; rest >= 255 * sizeof ff; rest -= 255 * sizeof ff)
        if (!vmax_put(out, ff, sizeof ff)) return 0;
    if (rest >= 255 && !vmax_put(out, ff, rest / 255)) return 0;
    return vmax_putc(out, (int)(rest % 255));
}

static int vmax_lz4_sequence(vmax_buf *out, const uint8_t *src, size_t start, size_t stop, size_t offset, size_t match) {
    size_t literal = stop - start;
    unsigned token_l = literal < 15 ? (unsigned)literal : 15, token_m = !offset ? 0 : match - 4 < 15 ? (unsigned)(match - 4) : 15;
    uint8_t off[2];
    if (!vmax_putc(out, (int)(token_l << 4 | token_m)) || (literal >= 15 && !vmax_lz4_count(out, literal - 15)) ||
        !vmax_put(out, src + start, literal))
        return 0;
    if (!offset) return 1;
    off[0] = (uint8_t)(offset & 255);
    off[1] = (uint8_t)(offset >> 8);
    return vmax_put(out, off, 2) && (match - 4 < 15 || vmax_lz4_count(out, match - 4 - 15));
}

/* lz4_encode: the greedy LZ4 block encoder every writer here shares, appended to out. */
static const char *vmax_lz4_encode(const uint8_t *src, size_t n, vmax_buf *out) {
    int32_t table[4096];
    size_t anchor = 0, i = 0, k;
    if (n > VMAX_LIMIT) return "record exceeds 1 GiB";
    for (k = 0; k < 4096; ++k) table[k] = -1;
    while (i + 13 <= n) {
        uint32_t v = vmax_le32(src + i);
        size_t h = (uint32_t)(v * UINT32_C(2654435761)) >> 20;
        int32_t c = table[h];
        table[h] = (int32_t)i;
        if (c >= 0 && i - (size_t)c <= 65535 && vmax_le32(src + c) == v) {
            size_t m = 4;
            while (i + m + 5 < n && src[(size_t)c + m] == src[i + m]) ++m;
            if (!vmax_lz4_sequence(out, src, anchor, i, i - (size_t)c, m)) return vmax_out_of_memory;
            i += m;
            anchor = i;
        } else ++i;
    }
    return vmax_lz4_sequence(out, src, anchor, n, 0, 0) ? NULL : vmax_out_of_memory;
}

/* Compact files */

/* _Record: stored holds the compressed payload from malloc once sealed with a codec. */
typedef struct { unsigned type, codec, stream; const uint8_t *payload; size_t n; vmax_buf stored; } vmax_wrec;

/* _sealed */
static const char *vmax_seal(vmax_wrec *r) {
    const char *error;
    if (r->stored.p || !r->codec) return NULL;
    if (!r->n) {
        r->codec = VMAX_RAW;
        return NULL;
    }
    if ((error = r->codec == VMAX_LZ4 ? vmax_lz4_encode(r->payload, r->n, &r->stored)
                                      : vmax_lzfse_encode(r->payload, r->n, &r->stored, r->stream))) {
        free(r->stored.p);
        r->stored.p = NULL;
        return error;
    }
    if (r->stored.n >= r->n) {
        free(r->stored.p);
        memset(&r->stored, 0, sizeof r->stored);
        r->codec = VMAX_RAW;
    }
    return NULL;
}

/* The file being written: a small batch keeps its sealed runs for the end, a streamed file frames each run at once. */
typedef struct {
    vmax_buf *out;
    unsigned kind;
    int streamed, stream;
    size_t limit;
    uint64_t inflated;
    vmax_wrec runs[8];
    size_t run_count;
} vmax_run_sink;

/* _append: seals and frames the record, then frees its compressed bytes. */
static const char *vmax_frame(vmax_run_sink *sink, vmax_wrec *r, int more) {
    vmax_buf *out = sink->out;
    vmax_record rec;
    const char *error;
    size_t need;
    if (sink->stream && r->n <= sink->limit) r->stream = 1;
    if ((error = vmax_seal(r))) return error;
    if (r->codec && (sink->inflated += r->n) > VMAX_LIMIT) error = "records inflate past 1 GiB";
    rec.kind = sink->kind;
    rec.type = r->type;
    rec.codec = r->codec;
    rec.more = more != 0;
    rec.decoded_size = (uint32_t)(r->n > VMAX_LIMIT ? VMAX_LIMIT + 1 : r->n);
    rec.stored = r->codec ? r->stored.p : r->payload;
    rec.size = r->codec ? r->stored.n : r->n;
    need = error ? 0 : vmax_write_record(NULL, 0, &rec);
    if (error) {
    } else if (!need) error = "record exceeds 1 GiB";
    else if (!vmax_reserve(out, need)) error = vmax_out_of_memory;
    else out->n += vmax_write_record(out->p + out->n, need, &rec);
    free(r->stored.p);
    memset(&r->stored, 0, sizeof r->stored);
    return error;
}

static int vmax_put_zigzag(vmax_buf *b, int64_t v) {
    uint64_t u = (uint64_t)v << 1 ^ (0 - (uint64_t)(v < 0));
    uint8_t p[10];
    size_t n = 0;
    for (; u >= 128; u >>= 7) p[n++] = (uint8_t)(u | 128);
    p[n++] = (uint8_t)u;
    return vmax_put(b, p, n);
}

/* _write_stats */
static int vmax_put_stats(vmax_buf *b, const vmax_stats *t) {
    const int64_t *vectors[6];
    unsigned flags = 0, n = 4, i, k;
    int ok;
    uint8_t f[2];
    vectors[0] = t->min, vectors[1] = t->max, vectors[2] = t->selected_min, vectors[3] = t->selected_max;
    if (vmax_vec_ne(t->extent_min, t->min)) flags |= 1, vectors[n++] = t->extent_min;
    if (vmax_vec_ne(t->extent_max, t->max)) flags |= 2, vectors[n++] = t->extent_max;
    flags |= (t->has_region ? 4u : 0) | (t->has_position_sum ? 8u : 0) | (t->has_extent_count ? 16u : 0) |
             (t->has_selected_position_sum ? 32u : 0) | (t->has_region && t->flat ? 64u : 0);
    for (i = 0; i < n; ++i)
        if (vectors[i][0] != (vectors[i][3] & 4681) || vectors[i][1] != (vectors[i][3] & 9362) ||
            vectors[i][2] != (vectors[i][3] & 18724))
            flags |= 1u << (8 + i);
    f[0] = (uint8_t)flags;
    f[1] = (uint8_t)(flags >> 8);
    ok = vmax_put(b, f, 2) && vmax_put_zigzag(b, t->count) && vmax_put_zigzag(b, t->selected_count) &&
         vmax_put_zigzag(b, t->extent_order);
    for (i = 0; i < n && ok; ++i) {
        ok = vmax_put_zigzag(b, vectors[i][3]);
        if (flags & (1u << (8 + i)))
            for (k = 0; k < 3 && ok; ++k) ok = vmax_put_zigzag(b, vectors[i][k]);
    }
    for (k = 0; k < 3 && ok && t->has_region; ++k)
        ok = vmax_put_zigzag(b, t->region_min[k]) && vmax_put_zigzag(b, t->region_max[k]);
    for (k = 0; k < 3 && ok && t->has_position_sum; ++k) ok = vmax_put_zigzag(b, t->position_sum[k]);
    if (ok && t->has_extent_count) ok = vmax_put_zigzag(b, t->extent_count);
    for (k = 0; k < 3 && ok && t->has_selected_position_sum; ++k) ok = vmax_put_zigzag(b, t->selected_position_sum[k]);
    return ok;
}

/* _packed_plane: count values every stride bytes from plane. */
static int vmax_packed_plane(vmax_buf *b, const uint8_t *plane, size_t count, size_t stride) {
    int16_t index[256];
    uint8_t table[16];
    unsigned entries = 0, bits, step;
    size_t i, encoded;
    memset(index, 0xff, sizeof index);
    for (i = 0; i < count; ++i) {
        uint8_t value = plane[i * stride];
        if (index[value] >= 0) continue;
        if (entries == 16) break;
        index[value] = (int16_t)entries;
        table[entries++] = value;
    }
    bits = entries <= 1 ? 0 : entries <= 2 ? 1 : entries <= 4 ? 2 : 4;
    encoded = (count * bits + 7) / 8;
    if (i < count || !entries || entries + encoded >= count) {
        if (!vmax_putc(b, 0) || !vmax_reserve(b, count)) return 0;
        for (i = 0; i < count; ++i) b->p[b->n + i] = plane[i * stride];
        b->n += count;
        return 1;
    }
    if (!vmax_putc(b, (int)entries) || !vmax_put(b, table, entries) || !vmax_reserve(b, encoded)) return 0;
    if (bits) {
        step = 8 / bits;
        for (i = 0; i < count; i += step) {
            unsigned byte = 0, j;
            for (j = 0; j < step && i + j < count; ++j) byte |= (unsigned)index[plane[(i + j) * stride]] << (j * bits);
            b->p[b->n++] = (uint8_t)byte;
        }
    }
    return 1;
}

/* _pack: packed bytes in out (or nothing when packing does not help) and the sample count. */
static int vmax_pack(const uint8_t *data, size_t count, vmax_buf *out, vmax_buf *planes, size_t *samples) {
    size_t i, occupied = 0, bitmap = (count + 7) / 8;
    out->n = 0;
    planes->n = 0;
    if (!vmax_reserve(planes, 2 * count)) return 0;
    for (i = 0; i < count; ++i) occupied += (data[2 * i] | data[2 * i + 1]) != 0;
    if (bitmap + 2 * occupied < 2 * count) {
        uint8_t *layers = planes->p, *colours = planes->p + count, *map;
        size_t k = 0;
        if (!vmax_reserve(out, bitmap)) return 0;
        map = out->p;
        out->n = bitmap;
        for (i = 0; i < bitmap; ++i) {
            unsigned bits = 0, j;
            for (j = 0; j < 8 && 8 * i + j < count; ++j) {
                const uint8_t *v = data + 16 * i + 2 * j;
                unsigned on = (v[0] | v[1]) != 0;
                bits |= on << j;
                layers[k] = v[0];
                colours[k] = v[1];
                k += on;
            }
            map[i] = (uint8_t)bits;
        }
        if (!vmax_packed_plane(out, layers, occupied, 1) || !vmax_packed_plane(out, colours, occupied, 1)) return 0;
        *samples = occupied;
    } else {
        if (!vmax_packed_plane(out, data, count, 2) || !vmax_packed_plane(out, data + 1, count, 2)) return 0;
        *samples = count;
    }
    if (out->n >= 2 * count) out->n = 0;
    return 1;
}

/* _pair_runs: 0 when the runs pass capacity. */
static int vmax_pair_runs_write(const uint8_t *data, size_t count, size_t capacity, vmax_buf *out) {
    size_t start = 0;
    out->n = 0;
    if (!vmax_reserve(out, capacity)) return -1;
    while (start < count) {
        uint8_t a = data[2 * start], b = data[2 * start + 1];
        size_t stop = start + 1, token;
        while (stop < count && data[2 * stop] == a && data[2 * stop + 1] == b) ++stop;
        token = 2 * (stop - start - 1) + ((a | b) ? 1 : 0);
        do {
            if (out->n == capacity) return 0;
            out->p[out->n++] = (uint8_t)((token & 127) | (token >= 128 ? 128 : 0));
            token >>= 7;
        } while (token);
        if (a | b) {
            if (capacity - out->n < 2) return 0;
            out->p[out->n++] = a;
            out->p[out->n++] = b;
        }
        start = stop;
    }
    return 1;
}

/* hashed: another piece has the same CRC-32C and length, so this one is found by the hash of its bytes. */
typedef struct {
    const uint8_t *data;
    size_t n;
    uint32_t mode, occupied, offset, length, crc;
    int hashed;
    uint64_t hash;
} vmax_piece;

static uint64_t vmax_fnv1a(const uint8_t *p, size_t n) {
    uint64_t h = UINT64_C(14695981039346656037);
    while (n--) h = (h ^ *p++) * UINT64_C(1099511628211);
    return h;
}

static size_t vmax_piece_slot(uint32_t crc, size_t n, uint64_t hash, size_t mask) {
    return (size_t)((((uint64_t)crc << 32 ^ n ^ hash) * UINT64_C(0x9E3779B97F4A7C15)) >> 32) & mask;
}

static const char *vmax_emit_run(vmax_run_sink *sink, const uint8_t *data, size_t n, vmax_wrec *sealed) {
    vmax_wrec r;
    const char *error;
    memset(&r, 0, sizeof r);
    if (sealed) r = *sealed, memset(sealed, 0, sizeof *sealed);
    r.type = VMAX_SDAT;
    if (!sealed || !r.stored.p) r.codec = n < 256 ? VMAX_LZ4 : VMAX_LZFSE;
    r.payload = data;
    r.n = n;
    if (sink->streamed) return vmax_frame(sink, &r, 1);
    if ((error = vmax_seal(&r))) return error;
    if (r.codec == VMAX_RAW) {
        uint8_t *copy = (uint8_t *)malloc(n ? n : 1);
        if (!copy) return vmax_out_of_memory;
        if (n) memcpy(copy, data, n);
        r.stored.p = copy;
        r.stored.n = n;
        r.payload = copy;
    }
    sink->runs[sink->run_count++] = r;
    return NULL;
}

static size_t vmax_wrec_size(const vmax_wrec *r) { return r->codec ? r->stored.n : r->n; }

/* _representation: the bytes in out and the descriptor mode; *sealed is set for the only snapshot of a file. */
static const char *vmax_representation(const uint8_t *data, size_t count, int small_batch, int single, vmax_buf *packed,
                                       vmax_buf *runs, vmax_buf *planes, const uint8_t **bytes, size_t *n,
                                       uint32_t *mode, size_t *occupied, vmax_wrec *sealed) {
    size_t samples, size;
    const char *error;
    int r;
    if (!vmax_pack(data, count, packed, planes, &samples)) return vmax_out_of_memory;
    size = packed->n ? packed->n : 2 * count;
    if (!packed->n) *bytes = data, *n = 2 * count, *mode = 4, *occupied = count;
    else *bytes = packed->p, *n = packed->n, *mode = samples == count ? 1 : 2, *occupied = samples;
    if (!small_batch || size < 64 || (single && size > 8192)) return NULL;
    if ((r = vmax_pair_runs_write(data, count, size + size / 4 < 8192 ? size + size / 4 : 8192, runs)) < 0)
        return vmax_out_of_memory;
    if (!r) return NULL;
    if (single) {
        vmax_wrec primary, alternate;
        memset(&primary, 0, sizeof primary);
        memset(&alternate, 0, sizeof alternate);
        primary.type = alternate.type = VMAX_SDAT;
        primary.payload = *bytes;
        primary.n = *n;
        primary.codec = *n < 256 ? VMAX_LZ4 : VMAX_LZFSE;
        alternate.payload = runs->p;
        alternate.n = runs->n;
        alternate.codec = runs->n < 256 ? VMAX_LZ4 : VMAX_LZFSE;
        if ((error = vmax_seal(&primary)) || (error = vmax_seal(&alternate))) {
            free(primary.stored.p);
            free(alternate.stored.p);
            return error;
        }
        if (vmax_wrec_size(&primary) <= vmax_wrec_size(&alternate)) {
            free(alternate.stored.p);
            *sealed = primary;
            return NULL;
        }
        free(primary.stored.p);
        *sealed = alternate;
    }
    *bytes = runs->p;
    *n = runs->n;
    *mode = 5;
    *occupied = count;
    return NULL;
}

static int vmax_put_le(vmax_buf *b, uint64_t v, unsigned n) {
    uint8_t p[8];
    unsigned i;
    for (i = 0; i < n; ++i) p[i] = (uint8_t)(v >> (8 * i));
    return vmax_put(b, p, n);
}

static int vmax_has_masks(const vmax_snapshot *s) { return s->mask[0] != VMAX_MASK_ABSENT || s->mask[1] != VMAX_MASK_ABSENT; }

/* _mask_record's payload */
static int vmax_mask_payload(const vmax_snapshot *s, size_t count, vmax_buf *out) {
    const vmax_snapshot *previous = NULL;
    size_t i, j;
    for (i = 0; i < count; ++i) {
        unsigned modes[2], k;
        for (k = 0; k < 2; ++k) {
            int state = vmax_has_masks(&s[i]) ? s[i].mask[k] : VMAX_MASK_ABSENT;
            modes[k] = state == VMAX_MASK_ABSENT ? 0 : state == VMAX_MASK_EMPTY ? 1
                       : previous && previous->mask[k] == VMAX_MASK_PRESENT &&
                               !memcmp(previous->mask_bytes[k], s[i].mask_bytes[k], 256) ? 2 : 3;
        }
        if (!vmax_putc(out, (int)(modes[0] | modes[1] << 2))) return 0;
        for (k = 0; k < 2; ++k) {
            const uint8_t *m = s[i].mask_bytes[k];
            size_t nonzero = 0;
            if (modes[k] != 3) continue;
            for (j = 0; j < 256; ++j) nonzero += m[j] != 0;
            if (nonzero >= 128) {
                if (!vmax_putc(out, 255) || !vmax_put(out, m, 256)) return 0;
                continue;
            }
            if (!vmax_putc(out, (int)nonzero)) return 0;
            for (j = 0; j < 256; ++j)
                if (m[j] && (!vmax_putc(out, (int)j) || !vmax_putc(out, m[j]))) return 0;
        }
        previous = vmax_has_masks(&s[i]) ? &s[i] : NULL;
    }
    return 1;
}

static const char *vmax_check_snapshot(const vmax_snapshot *s) {
    vmax_reader r;
    vmax_arena a = {0, 0};
    const char *error;
    unsigned k;
    if (s->session < INT32_MIN || s->session > INT32_MAX || s->chunk < 0 || s->chunk >= 4096 || s->type < 0 ||
        s->type >= 256)
        return "snapshot identifier out of range";
    if (s->voxels == VMAX_VOXELS_SPAN && s->count) {
        if (!s->bytes || s->first >= VMAX_CHUNK_VOXELS || s->count > VMAX_CHUNK_VOXELS - s->first)
            return "snapshot voxels outside the chunk";
    } else if (s->voxels == VMAX_VOXELS_EMPTY || s->voxels == VMAX_VOXELS_SPAN) {
        if (s->first > VMAX_CHUNK_VOXELS) return "empty snapshot offset outside the chunk";
    } else if (s->voxels != VMAX_VOXELS_ABSENT) return "unknown snapshot voxel state";
    for (k = 0; k < 2; ++k)
        if (s->mask[k] < VMAX_MASK_ABSENT || s->mask[k] > VMAX_MASK_PRESENT ||
            (s->mask[k] == VMAX_MASK_PRESENT && !s->mask_bytes[k]))
            return "invalid snapshot layer mask";
    if (!s->extras) return NULL;
    if (!s->extras_size || s->extras[0] >> 5 != 5) return "snapshot extension is not a CBOR map";
    r.p = s->extras;
    r.n = s->extras_size;
    r.at = 0;
    error = vmax_cbor_skip(&r, 1, &a);
    vmax_arena_free(&a);
    if (!error && r.at != r.n) error = "trailing snapshot extension bytes";
    return error;
}

/* _encode_runs: the SIDX payload in index, the runs through sink; mask is set when a MASK record follows. */
static const char *vmax_encode_runs(const vmax_snapshot *s, size_t count, size_t limit, vmax_run_sink *sink,
                                    vmax_buf *index, int *mask) {
    vmax_buf run = {0, 0, 0}, packed = {0, 0, 0}, runs = {0, 0, 0}, planes = {0, 0, 0};
    vmax_piece *pieces = NULL;
    uint32_t *slots = NULL;
    size_t piece_count = 0, slot_mask = 0, i, voxel_size = 0, extras = 0;
    uint64_t total = 0;
    const vmax_piece *previous = NULL;
    vmax_wrec single;
    const char *error = NULL;
    int small_batch;
    memset(&single, 0, sizeof single);
    *mask = 0;
    if (count <= 8)
        for (i = 0; i < count; ++i) voxel_size += s[i].voxels == VMAX_VOXELS_SPAN ? 2 * (size_t)s[i].count : 0;
    small_batch = voxel_size >= 4096 && voxel_size <= 65536;
    for (slot_mask = 15; slot_mask < 2 * count; slot_mask = 2 * slot_mask + 1) continue;
    if (count > ((size_t)-1 / 2) / sizeof *pieces || !(pieces = (vmax_piece *)malloc((count ? count : 1) * sizeof *pieces)) ||
        !(slots = (uint32_t *)calloc(slot_mask + 1, sizeof *slots)) || !vmax_put_le(index, count, 4))
        error = vmax_out_of_memory;
    if (!error && count > UINT32_MAX) error = "too many snapshots";
    for (i = 0; i < count && !error; ++i) {
        const vmax_snapshot *v = &s[i];
        const vmax_piece *piece = NULL;
        const uint8_t *data = v->bytes;
        size_t n = 2 * (size_t)v->count;
        if ((error = vmax_check_snapshot(v))) break;
        if (!vmax_put_le(index, (uint64_t)(uint32_t)(int32_t)v->session, 4) || !vmax_put_le(index, (uint64_t)v->chunk, 2) ||
            !vmax_put_le(index, (uint64_t)v->type, 1)) {
            error = vmax_out_of_memory;
            break;
        }
        extras += v->extras != NULL;
        *mask |= vmax_has_masks(v);
        if (v->voxels != VMAX_VOXELS_SPAN || !v->count) {
            uint8_t d[19];
            memset(d, 0, sizeof d);
            if (v->voxels != VMAX_VOXELS_ABSENT) {
                d[0] = 3;
                d[1] = (uint8_t)v->first;
                d[2] = (uint8_t)(v->first >> 8);
            }
            if (!vmax_put(index, d, sizeof d)) error = vmax_out_of_memory;
            continue;
        }
        if (previous && previous->n == n && (previous->data == data || !memcmp(previous->data, data, n))) piece = previous;
        else {
            uint32_t crc = vmax_crc32c(data, n, 0);
            uint64_t hash = 0;
            int hashed = 0, collided = 0;
            size_t slot;
            for (;;) {
                for (slot = vmax_piece_slot(crc, n, hash, slot_mask); slots[slot]; slot = (slot + 1) & slot_mask) {
                    const vmax_piece *p = &pieces[slots[slot] - 1];
                    if (p->crc != crc || p->n != n || p->hashed != hashed || p->hash != hash) continue;
                    if (!memcmp(p->data, data, n)) piece = p;
                    else collided = !hashed;
                    if (piece || collided) break;
                }
                if (piece || hashed || !collided) break;
                hashed = 1;
                hash = vmax_fnv1a(data, n);
            }
            if (!piece) {
                vmax_piece *p = &pieces[piece_count];
                const uint8_t *bytes;
                size_t length, occupied;
                uint32_t mode;
                if ((error = vmax_representation(data, v->count, small_batch, count == 1, &packed, &runs, &planes, &bytes,
                                                 &length, &mode, &occupied, &single)))
                    break;
                if (run.n && run.n + length > limit) {
                    if ((error = vmax_emit_run(sink, run.p, run.n, NULL))) break;
                    run.n = 0;
                }
                if (total + length > UINT32_MAX) {
                    error = "snapshot data exceeds 4 GiB";
                    break;
                }
                if (!vmax_put(&run, bytes, length)) {
                    error = vmax_out_of_memory;
                    break;
                }
                p->data = data;
                p->n = n;
                p->mode = mode;
                p->occupied = (uint32_t)occupied;
                p->offset = (uint32_t)total;
                p->length = (uint32_t)length;
                p->crc = crc;
                p->hashed = hashed;
                p->hash = hash;
                slots[slot] = (uint32_t)++piece_count;
                total += length;
                piece = p;
            }
        }
        previous = piece;
        if (!vmax_put_le(index, piece->mode, 1) || !vmax_put_le(index, v->first, 2) || !vmax_put_le(index, v->count, 2) ||
            !vmax_put_le(index, piece->occupied, 2) || !vmax_put_le(index, piece->offset, 4) ||
            !vmax_put_le(index, piece->length, 4) || !vmax_put_le(index, piece->crc, 4))
            error = vmax_out_of_memory;
    }
    if (!error && run.n) error = vmax_emit_run(sink, run.p, run.n, single.stored.p ? &single : NULL);
    for (i = 0; i < count && !error; ++i)
        if (!vmax_put_stats(index, &s[i].stats)) error = vmax_out_of_memory;
    if (!error && extras) {
        if (!vmax_cbor_head(index, 5, extras)) error = vmax_out_of_memory;
        for (i = 0; i < count && !error; ++i)
            if (s[i].extras && (!vmax_cbor_head(index, 0, i) || !vmax_put(index, s[i].extras, s[i].extras_size)))
                error = vmax_out_of_memory;
    }
    free(single.stored.p);
    free(run.p);
    free(packed.p);
    free(runs.p);
    free(planes.p);
    free(pieces);
    free(slots);
    return error;
}

/* write_contents and write_history: metadata is NULL for a history. */
static const char *vmax_write_compact(unsigned kind, const uint8_t *metadata, size_t metadata_size,
                                      const vmax_snapshot *s, size_t count, vmax_buf *out) {
    vmax_wrec meta, index, masks;
    vmax_buf sidx = {0, 0, 0}, mask_bytes = {0, 0, 0};
    vmax_run_sink sink;
    const char *error = NULL;
    size_t i, voxels = 0;
    int mask = 0;
    memset(&meta, 0, sizeof meta);
    memset(&index, 0, sizeof index);
    memset(&masks, 0, sizeof masks);
    memset(&sink, 0, sizeof sink);
    sink.out = out;
    sink.kind = kind;
    if (!vmax_put(out, "VXC\032", 4)) return vmax_out_of_memory;
    if (metadata) {
        meta.type = VMAX_META;
        meta.payload = metadata;
        meta.n = metadata_size;
        if ((error = vmax_lzfse_encode(metadata, metadata_size, &meta.stored, 1))) goto done;
        if (meta.stored.n && meta.stored.n <= metadata_size) meta.codec = VMAX_LZFSE;
        else free(meta.stored.p), memset(&meta.stored, 0, sizeof meta.stored);
        if (!count) {
            error = vmax_frame(&sink, &meta, 0);
            goto done;
        }
    } else if (!count) {
        index.type = VMAX_NONE;
        error = vmax_frame(&sink, &index, 0);
        goto done;
    }
    sink.streamed = count > 8;
    for (i = 0; i < count; ++i) voxels += s[i].voxels == VMAX_VOXELS_SPAN ? 2 * (size_t)s[i].count : 0;
    if (metadata && (error = vmax_frame(&sink, &meta, 1))) goto done;
    sink.limit = !sink.streamed || kind == VMAX_HISTORY || voxels >= (size_t)128 << 20 ? (size_t)1 << 20 : (size_t)64 << 10;
    sink.stream = sink.streamed && metadata && metadata_size >= 4096;
    if ((error = vmax_encode_runs(s, count, sink.limit, &sink, &sidx, &mask))) goto done;
    index.type = VMAX_SIDX;
    index.codec = VMAX_LZ4;
    for (i = 0; i < count; ++i)
        if (s[i].extras) index.codec = VMAX_LZFSE;
    index.payload = sidx.p;
    index.n = sidx.n;
    if (mask) {
        if (!vmax_mask_payload(s, count, &mask_bytes)) {
            error = vmax_out_of_memory;
            goto done;
        }
        masks.type = VMAX_MASK;
        masks.codec = VMAX_LZ4;
        masks.payload = mask_bytes.p;
        masks.n = mask_bytes.n;
    }
    if (sink.streamed) {
        if ((mask && (error = vmax_frame(&sink, &masks, 1))) || (error = vmax_frame(&sink, &index, 0))) goto done;
    } else {
        if ((error = vmax_frame(&sink, &index, sink.run_count || mask))) goto done;
        for (i = 0; i < sink.run_count && !error; ++i) {
            vmax_wrec *r = &sink.runs[i];
            if (r->codec == VMAX_RAW) {
                vmax_buf copy = r->stored;
                memset(&r->stored, 0, sizeof r->stored);
                error = vmax_frame(&sink, r, i + 1 < sink.run_count || mask);
                free(copy.p);
            } else error = vmax_frame(&sink, r, i + 1 < sink.run_count || mask);
        }
        if (!error && mask) error = vmax_frame(&sink, &masks, 0);
    }
done:
    for (i = 0; i < sink.run_count; ++i) free(sink.runs[i].stored.p);
    free(meta.stored.p);
    free(sidx.p);
    free(mask_bytes.p);
    return error;
}

/* Binary property lists as swift-foundation's PropertyListEncoder writes them (plist_dumps) */

/* A value type of the writer only: the snapshot entries of the object being written. */
#define VMAX_SNAPSHOT_LIST 64

typedef struct {
    vmax_buf out;                  /* "bplist00", then every object in index order with 4-byte references */
    uint32_t *at;                  /* where each object starts in out */
    size_t count, at_cap;
    uint32_t *slots, *hashes;      /* scalars shared by value: object index + 1, 0 when empty */
    size_t slot_cap, shared;
    const vmax_object *object;
    vmax_arena scratch;            /* one snapshot entry at a time */
} vmax_pw;

static int vmax_pw_add(vmax_pw *w, size_t start) {
    if (start > VMAX_LIMIT) return 0;
    if (w->count == w->at_cap) {
        size_t cap = w->at_cap ? 2 * w->at_cap : 1024;
        uint32_t *at = (uint32_t *)realloc(w->at, cap * sizeof *at);
        if (!at) return 0;
        w->at = at;
        w->at_cap = cap;
    }
    w->at[w->count++] = (uint32_t)start;
    return 1;
}

static int vmax_pw_int(vmax_buf *b, uint64_t u, int big) {
    uint8_t p[17];
    unsigned n, i;
    if (big) {
        memset(p, 0, 9);
        p[0] = 0x14;
        for (i = 0; i < 8; ++i) p[9 + i] = (uint8_t)(u >> (56 - 8 * i));
        return vmax_put(b, p, 17);
    }
    n = u < 256 ? 1 : u < 65536 ? 2 : u < UINT64_C(4294967296) ? 4 : 8;
    p[0] = (uint8_t)(n == 1 ? 0x10 : n == 2 ? 0x11 : n == 4 ? 0x12 : 0x13);
    for (i = 0; i < n; ++i) p[1 + i] = (uint8_t)(u >> (8 * (n - 1 - i)));
    return vmax_put(b, p, n + 1);
}

static int vmax_pw_length(vmax_buf *b, unsigned marker, size_t n) {
    if (n < 15) return vmax_putc(b, (int)(marker | n));
    return vmax_putc(b, (int)(marker | 15)) && vmax_pw_int(b, n, 0);
}

static uint32_t vmax_utf8_next(const uint8_t *s, size_t n, size_t *i) {
    uint32_t c = s[(*i)++];
    unsigned need = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
    if (c < 0x80) return c;
    if (!need || n - *i < need) return 0xfffd;
    for (c &= 0x3fu >> need; need--;) c = c << 6 | (s[(*i)++] & 63u);
    return c;
}

static int vmax_pw_string(vmax_buf *b, const uint8_t *s, size_t n) {
    size_t i, units = 0;
    for (i = 0; i < n && s[i] < 0x80; ++i) continue;
    if (i == n) return vmax_pw_length(b, 0x50, n) && vmax_put(b, s, n);
    for (i = 0; i < n;) units += vmax_utf8_next(s, n, &i) >= 0x10000 ? 2 : 1;
    if (!vmax_pw_length(b, 0x60, units) || !vmax_reserve(b, 2 * units)) return 0;
    for (i = 0; i < n;) {
        uint32_t c = vmax_utf8_next(s, n, &i);
        uint8_t *p = b->p + b->n;
        if (c >= 0x10000) {
            uint32_t hi = 0xd800 + ((c - 0x10000) >> 10), lo = 0xdc00 + ((c - 0x10000) & 0x3ff);
            p[0] = (uint8_t)(hi >> 8), p[1] = (uint8_t)hi, p[2] = (uint8_t)(lo >> 8), p[3] = (uint8_t)lo;
            b->n += 4;
        } else {
            p[0] = (uint8_t)(c >> 8), p[1] = (uint8_t)c;
            b->n += 2;
        }
    }
    return 1;
}

static double vmax_pw_real(const uint8_t *p) {
    if (p[0] == 0x22) {
        uint32_t bits = (uint32_t)vmax_be(p + 1, 4);
        float f;
        memcpy(&f, &bits, 4);
        return f;
    }
    return vmax_bits_double(vmax_be(p + 1, 8));
}

static int vmax_pw_grow(vmax_pw *w) {
    size_t cap = w->slot_cap ? 2 * w->slot_cap : 4096, i;
    uint32_t *slots = (uint32_t *)calloc(cap, sizeof *slots), *hashes = (uint32_t *)malloc(cap * sizeof *hashes);
    if (!slots || !hashes) {
        free(slots);
        free(hashes);
        return 0;
    }
    for (i = 0; i < w->slot_cap; ++i)
        if (w->slots[i]) {
            size_t slot = w->hashes[i] & (cap - 1);
            while (slots[slot]) slot = (slot + 1) & (cap - 1);
            slots[slot] = w->slots[i];
            hashes[slot] = w->hashes[i];
        }
    free(w->slots);
    free(w->hashes);
    w->slots = slots;
    w->hashes = hashes;
    w->slot_cap = cap;
    return 1;
}

/* The scalar written from start to the end of out becomes an object, unless an equal one exists: then out drops it.
 * Booleans, integers, each real width, dates, strings and data are separate types; 0.0 equals -0.0; NaN equals nothing. */
static const char *vmax_pw_share(vmax_pw *w, size_t start, uint32_t *index) {
    const uint8_t *p = w->out.p + start;
    size_t n = w->out.n - start, slot;
    int real = p[0] == 0x22 || p[0] == 0x23 || p[0] == 0x33;
    double d = real ? vmax_pw_real(p) : 0;
    uint32_t h;
    if (real && d != d) {
        *index = (uint32_t)w->count;
        return vmax_pw_add(w, start) ? NULL : vmax_out_of_memory;
    }
    if (real && d == 0) {
        uint8_t zero[9];
        memset(zero, 0, sizeof zero);
        zero[0] = p[0];
        h = vmax_crc32c(zero, n, 0);
    } else h = vmax_crc32c(p, n, 0);
    if (2 * (w->shared + 1) > w->slot_cap && !vmax_pw_grow(w)) return vmax_out_of_memory;
    for (slot = h & (w->slot_cap - 1); w->slots[slot]; slot = (slot + 1) & (w->slot_cap - 1)) {
        size_t i = w->slots[slot] - 1, end = i + 1 < w->count ? w->at[i + 1] : start;
        const uint8_t *q = w->out.p + w->at[i];
        if (w->hashes[slot] != h) continue;
        if (real ? q[0] == p[0] && vmax_pw_real(q) == d : end - w->at[i] == n && !memcmp(q, p, n)) {
            w->out.n = start;
            *index = (uint32_t)i;
            return NULL;
        }
    }
    *index = (uint32_t)w->count;
    if (!vmax_pw_add(w, start)) return vmax_out_of_memory;
    w->slots[slot] = (uint32_t)w->count;
    w->hashes[slot] = h;
    ++w->shared;
    return NULL;
}

static const char *vmax_pw_entry(vmax_pw *w, const vmax_snapshot *s, uint32_t *index, int depth);

static const char *vmax_pw_visit(vmax_pw *w, const vmax_value *v, uint32_t *index, int depth) {
    size_t start = w->out.n, n, refs, at, i;
    vmax_key_ref small[16], *order = small;
    const char *error = NULL;
    int ok;
    if (depth > 4 * VMAX_MAX_DEPTH) return "property list nested too deeply";
    switch (v->type) {
    case VMAX_BOOL: ok = vmax_putc(&w->out, v->u ? 0x09 : 0x08); break;
    case VMAX_INT: ok = vmax_pw_int(&w->out, v->u, v->width != 8 && v->u > (uint64_t)INT64_MAX); break;
    case VMAX_UNSIGNED: ok = vmax_pw_int(&w->out, v->u, v->u > (uint64_t)INT64_MAX); break;
    case VMAX_NEGATIVE:
        if (v->u > (uint64_t)INT64_MAX) return "value has no property list form";
        ok = vmax_pw_int(&w->out, ~v->u, 0);
        break;
    case VMAX_REAL:
    case VMAX_DATE: {
        uint8_t p[9];
        uint64_t bits;
        unsigned k, width = v->type == VMAX_REAL && v->width == 4 ? 4 : 8;
        if (width == 4) {
            float f = (float)v->d;
            uint32_t b32;
            memcpy(&b32, &f, 4);
            bits = b32;
        } else memcpy(&bits, &v->d, 8);
        p[0] = (uint8_t)(v->type == VMAX_DATE ? 0x33 : width == 4 ? 0x22 : 0x23);
        for (k = 0; k < width; ++k) p[1 + k] = (uint8_t)(bits >> (8 * (width - 1 - k)));
        ok = vmax_put(&w->out, p, width + 1);
        break;
    }
    case VMAX_STRING: ok = vmax_pw_string(&w->out, v->s, v->n); break;
    case VMAX_DATA: ok = vmax_pw_length(&w->out, 0x40, v->n) && vmax_put(&w->out, v->s, v->n); break;
    case VMAX_ARRAY:
    case VMAX_DICT:
    case VMAX_SNAPSHOT_LIST:
        n = v->type == VMAX_SNAPSHOT_LIST ? w->object->snapshot_count : v->n;
        refs = v->type == VMAX_DICT ? 2 * n : n;
        *index = (uint32_t)w->count;
        if (!vmax_pw_add(w, start) || !vmax_pw_length(&w->out, v->type == VMAX_DICT ? 0xd0 : 0xa0, n) ||
            refs > ((size_t)-1 / 8) || !vmax_reserve(&w->out, 4 * refs))
            return vmax_out_of_memory;
        at = w->out.n;
        memset(w->out.p + at, 0, 4 * refs);
        w->out.n += 4 * refs;
        if (v->type == VMAX_DICT && n) {
            if (n > 16 && !(order = (vmax_key_ref *)malloc(n * sizeof *order))) return vmax_out_of_memory;
            for (i = 0; i < n && !error; ++i) {
                if (v->items[2 * i].type != VMAX_STRING) error = "property list dictionary key is not a string";
                order[i].s = v->items[2 * i].s;
                order[i].n = v->items[2 * i].n;
                order[i].index = i;
            }
            if (!error) qsort(order, n, sizeof *order, vmax_key_cmp);
        }
        for (i = 0; i < refs && !error; ++i) {
            uint32_t child;
            uint8_t *slot;
            if (v->type == VMAX_SNAPSHOT_LIST) error = vmax_pw_entry(w, &w->object->snapshots[i], &child, depth + 1);
            else if (v->type == VMAX_ARRAY) error = vmax_pw_visit(w, &v->items[i], &child, depth + 1);
            else error = vmax_pw_visit(w, &v->items[i < n ? 2 * order[i].index : 2 * order[i - n].index + 1], &child,
                                       depth + 1);
            if (error) break;
            slot = w->out.p + at + 4 * i;
            slot[0] = (uint8_t)(child >> 24), slot[1] = (uint8_t)(child >> 16), slot[2] = (uint8_t)(child >> 8);
            slot[3] = (uint8_t)child;
        }
        if (order != small) free(order);
        return error;
    default:
        return "unsupported property list value";
    }
    if (!ok) return vmax_out_of_memory;
    return vmax_pw_share(w, start, index);
}

static int vmax_byte_length(uint64_t v) {
    int n = 1;
    while (n < 8 && v >> (8 * n)) ++n;
    return n;
}

/* The objects with references at their final width, the offset table and the trailer; *out takes the buffer. */
static const char *vmax_pw_finish(vmax_pw *w, uint8_t **out, size_t *size) {
    uint8_t *p = w->out.p;
    size_t o = 8, i, k, count = w->count, table;
    unsigned ref = (unsigned)vmax_byte_length(count), offset;
    for (i = 0; i < count; ++i) {
        size_t start = w->at[i], end = i + 1 < count ? w->at[i + 1] : w->out.n;
        unsigned marker = p[start];
        w->at[i] = (uint32_t)o;
        if (marker >> 4 == 0xa || marker >> 4 == 0xd) {
            size_t n = marker & 15, head = 1, refs;
            if (n == 15) {
                unsigned width = 1u << (p[start + 1] & 15);
                n = (size_t)vmax_be(p + start + 2, width);
                head = 2 + width;
            }
            refs = marker >> 4 == 0xd ? 2 * n : n;
            memmove(p + o, p + start, head);
            o += head;
            for (k = 0; k < refs; ++k) {
                uint32_t r = (uint32_t)vmax_be(p + start + head + 4 * k, 4);
                unsigned b;
                for (b = 0; b < ref; ++b) p[o + b] = (uint8_t)(r >> (8 * (ref - 1 - b)));
                o += ref;
            }
        } else {
            memmove(p + o, p + start, end - start);
            o += end - start;
        }
    }
    table = o;
    offset = (unsigned)vmax_byte_length(table);
    if (table > VMAX_LIMIT) return "property list exceeds 1 GiB";
    w->out.n = o;
    if (!vmax_reserve(&w->out, count * offset + 32)) return vmax_out_of_memory;
    p = w->out.p;
    for (i = 0; i < count; ++i)
        for (k = 0; k < offset; ++k) p[w->out.n++] = (uint8_t)(w->at[i] >> (8 * (offset - 1 - k)));
    memset(p + w->out.n, 0, 32);
    p[w->out.n + 6] = (uint8_t)offset;
    p[w->out.n + 7] = (uint8_t)ref;
    for (k = 0; k < 8; ++k) {
        p[w->out.n + 8 + k] = (uint8_t)((uint64_t)count >> (56 - 8 * k));
        p[w->out.n + 24 + k] = (uint8_t)((uint64_t)table >> (56 - 8 * k));
    }
    w->out.n += 32;
    *out = w->out.p;
    *size = w->out.n;
    w->out.p = NULL;
    return NULL;
}

static void vmax_pw_free(vmax_pw *w) {
    free(w->out.p);
    free(w->at);
    free(w->slots);
    free(w->hashes);
    vmax_arena_free(&w->scratch);
}

/* plist_dumps of root, every dictionary in sorted key order; object supplies VMAX_SNAPSHOT_LIST. */
static const char *vmax_plist_dumps(const vmax_value *root, const vmax_object *object, uint8_t **out, size_t *size) {
    vmax_pw w;
    uint32_t top;
    const char *error;
    memset(&w, 0, sizeof w);
    w.object = object;
    if (!vmax_put(&w.out, "bplist00", 8)) return vmax_out_of_memory;
    if (!(error = vmax_pw_visit(&w, root, &top, 0))) error = vmax_pw_finish(&w, out, size);
    vmax_pw_free(&w);
    return error;
}

static int vmax_text_equal(const vmax_value *a, const vmax_value *b) {
    return a->type == VMAX_STRING && b->type == VMAX_STRING && a->n == b->n && (!a->n || !memcmp(a->s, b->s, a->n));
}

/* SnapshotFileFields.restore. Only text keys meet, so a key of another type is added, and refused later. */
static const char *vmax_restore(vmax_arena *a, const vmax_value *value, const vmax_value *fields, vmax_value *out,
                                int depth) {
    vmax_value base = *value;
    size_t i, j, n;
    if (depth > VMAX_MAX_DEPTH) return "snapshot extension nested too deeply";
    if (base.type != VMAX_DICT || fields->type != VMAX_DICT) {
        *out = *fields;
        return NULL;
    }
    *out = base;
    if (!(out->items = (vmax_value *)vmax_alloc_array(a, 2 * (base.n + fields->n) + 2, sizeof(vmax_value))))
        return vmax_out_of_memory;
    if (base.n) memcpy(out->items, base.items, 2 * base.n * sizeof(vmax_value));
    n = base.n;
    for (i = 0; i < fields->n; ++i) {
        const vmax_value *key = &fields->items[2 * i], *v = &fields->items[2 * i + 1];
        const char *error;
        if (v->type == VMAX_UNDEFINED) return "snapshot extension holds undefined";
        for (j = 0; j < n && !vmax_text_equal(&out->items[2 * j], key); ++j) continue;
        if (v->type == VMAX_NULL) {
            if (j < n) {
                memmove(&out->items[2 * j], &out->items[2 * j + 2], 2 * (n - j - 1) * sizeof(vmax_value));
                --n;
            }
        } else if (j < n) {
            if ((error = vmax_restore(a, &out->items[2 * j + 1], v, &out->items[2 * j + 1], depth + 1))) return error;
        } else {
            out->items[2 * n] = *key;
            out->items[2 * n + 1] = *v;
            ++n;
        }
    }
    out->n = n;
    return NULL;
}

static int vmax_app_float_key(const vmax_value *key) {
    static const char *const keys[] = {"aq", "o", "t_p", "t_r", "t_s", "t_po", "t_prp", "e_c", "e_mi", "e_ma", "e_cm",
                                       "ikb", "sic", "mc", "rc"};
    size_t i;
    for (i = 0; key && i < sizeof keys / sizeof *keys; ++i)
        if (vmax_is_key(key, keys[i])) return 1;
    return 0;
}

/* V1Values.plist with the app's float keys. Refused where the reference converters disagree: map keys that are not
 * text, undefined, and integers below -2^63. */
static const char *vmax_cbor_plist(vmax_arena *a, const vmax_value *c, const vmax_value *key, vmax_value *out, int depth) {
    size_t i;
    const char *error;
    if (depth > VMAX_MAX_DEPTH) return "snapshot extension nested too deeply";
    memset(out, 0, sizeof *out);
    switch (c->type) {
    case VMAX_BOOL:
    case VMAX_STRING:
    case VMAX_DATA:
        *out = *c;
        return NULL;
    case VMAX_UNSIGNED:
    case VMAX_SIMPLE:
        out->type = VMAX_INT;
        out->u = c->u;
        out->width = c->u > (uint64_t)INT64_MAX ? 16 : 8;
        return NULL;
    case VMAX_NEGATIVE:
        if (c->u > (uint64_t)INT64_MAX) return "snapshot extension integer below -2^63";
        out->type = VMAX_INT;
        out->u = ~c->u;
        out->width = 8;
        return NULL;
    case VMAX_REAL:
        out->type = VMAX_REAL;
        out->d = c->d;
        out->width = vmax_app_float_key(key) &&
                             (c->d != c->d || (c->d - c->d == 0 ? c->d >= -FLT_MAX && c->d <= FLT_MAX &&
                                                                      (double)(float)c->d == c->d
                                                                : 1))
                         ? 4 : 8;
        return NULL;
    case VMAX_NULL:
        out->type = VMAX_STRING;
        out->s = (const uint8_t *)"";
        return NULL;
    case VMAX_TAG:
        if (c->u != 1) return vmax_cbor_plist(a, c->items, key, out, depth + 1);
        out->type = VMAX_DATE;
        if (c->items->type == VMAX_UNSIGNED) out->d = (double)c->items->u;
        else if (c->items->type == VMAX_NEGATIVE) {
            if (c->items->u > (uint64_t)INT64_MAX) return "snapshot extension integer below -2^63";
            out->d = (double)(-1 - (int64_t)c->items->u);
        } else if (c->items->type == VMAX_REAL) out->d = c->items->d;
        out->d -= 978307200.0;
        return NULL;
    case VMAX_ARRAY:
    case VMAX_DICT:
        *out = *c;
        if (!c->n) return NULL;
        if (!(out->items = (vmax_value *)vmax_alloc_array(a, c->type == VMAX_DICT ? 2 * c->n : c->n, sizeof(vmax_value))))
            return vmax_out_of_memory;
        for (i = 0; i < c->n; ++i) {
            if (c->type == VMAX_ARRAY) {
                if ((error = vmax_cbor_plist(a, &c->items[i], key, &out->items[i], depth + 1))) return error;
                continue;
            }
            if (c->items[2 * i].type != VMAX_STRING) return "snapshot extension map key is not text";
            out->items[2 * i] = c->items[2 * i];
            if ((error = vmax_cbor_plist(a, &c->items[2 * i + 1], &c->items[2 * i], &out->items[2 * i + 1], depth + 1)))
                return error;
        }
        return NULL;
    default:
        return "snapshot extension value has no property list form";
    }
}

static const char vmax_not_writable[] =
    "snapshot cannot be written in the original encoding: its statistics must cover its voxels";
static const char vmax_voxels_dropped[] =
    "snapshot cannot be written in the original encoding: it holds voxels but its statistics count none";

/* _older_entry */
static const char *vmax_pw_entry(vmax_pw *w, const vmax_snapshot *s, uint32_t *index, int depth) {
    vmax_value *generated, fields, restored, entry;
    vmax_snapshot check;
    const char *error;
    if (s->voxels == VMAX_VOXELS_SPAN && (s->stats.count == 0 || (s->type == 5 && s->stats.selected_count == 0))) {
        size_t i;
        for (i = 0; i < 2 * (size_t)s->count; ++i)
            if (s->bytes[i]) return vmax_voxels_dropped;
    }
    vmax_arena_reset(&w->scratch);
    if (!(generated = vmax_generated(&w->scratch, s))) return vmax_out_of_memory;
    restored = *generated;
    if ((s->extras && ((error = vmax_cbor_decode(s->extras, s->extras_size, &w->scratch, &fields)) ||
                       (error = vmax_restore(&w->scratch, generated, &fields, &restored, 0)))) ||
        (error = vmax_cbor_plist(&w->scratch, &restored, NULL, &entry, 0)))
        return error;
    if (vmax_v1_entry(NULL, NULL, &entry, &check, 1)) return vmax_not_writable;
    return vmax_pw_visit(w, &entry, index, depth);
}

/* _contents_v1, or the history's entry list. *plist is NULL when the metadata bytes are kept: then *keep holds them. */
static const char *vmax_object_plist(const vmax_object *o, uint8_t **plist, size_t *size, const uint8_t **keep) {
    vmax_value list, root;
    const vmax_value *meta = o->metadata, *v;
    const char *error;
    size_t i;
    *plist = NULL;
    *keep = NULL;
    memset(&list, 0, sizeof list);
    list.type = VMAX_SNAPSHOT_LIST;
    if (o->kind == VMAX_HISTORY) return vmax_plist_dumps(&list, o, plist, size);
    v = vmax_dict_get(meta, "snapshots");
    if (vmax_version(meta) < 4) {
        if (o->snapshot_count || !vmax_is(vmax_dict_get(meta, "chunks"), VMAX_DATA) ||
            !vmax_all(vmax_dict_get(meta, "voxels"), VMAX_DATA))
            return "legacy object";
    } else if (o->snapshot_count || !vmax_is(v, VMAX_ARRAY) || v->n) {
        vmax_value *items = (vmax_value *)malloc((2 * meta->n + 2) * sizeof *items);
        if (vmax_has_uid(meta)) {
            free(items);
            return "unsupported property list value";
        }
        if (!items) return vmax_out_of_memory;
        root = *meta;
        root.items = items;
        if (meta->n) memcpy(items, meta->items, 2 * meta->n * sizeof *items);
        for (i = 0; i < meta->n && !vmax_is_key(&items[2 * i], "snapshots"); ++i) continue;
        if (i == meta->n) vmax_set_text(&items[2 * root.n++], "snapshots");
        items[2 * i + 1] = list;
        error = vmax_plist_dumps(&root, o, plist, size);
        free(items);
        return error;
    }
    *keep = o->metadata_bytes;
    *size = o->metadata_size;
    return NULL;
}

/* The compact object o in the original encoding or as its plist, into out. Frees o, as soon as its plist is built. */
static const char *vmax_encode_object(vmax_object *o, unsigned output, vmax_buf *out) {
    uint8_t *plist;
    const uint8_t *keep;
    size_t size;
    const char *error = vmax_object_plist(o, &plist, &size, &keep);
    if (error || plist) vmax_object_free(o);
    if (error) return error;
    if (plist) {
        vmax_arena *a = vmax_arena_new();
        vmax_value *root;
        if (!a) error = vmax_out_of_memory;
        else {
            error = vmax_bplist_parse(plist, size, a, &root);
            vmax_owner_free(a);
        }
        if (error) {
            free(plist);
            return error;
        }
    }
    if (output == VMAX_ORIGINAL_FILE) error = vmax_lzfse_encode(plist ? plist : keep, size, out, 1);
    else if (plist) {
        free(out->p);
        out->p = plist;
        out->n = out->cap = size;
        return NULL;
    } else if (!vmax_put(out, keep, size)) error = vmax_out_of_memory;
    free(plist);
    vmax_object_free(o);
    return error;
}

static const char *vmax_finish_output(const char *error, vmax_buf *b, uint8_t **out, size_t *size) {
    if (!error && !b->p && !(b->p = (uint8_t *)malloc(1))) error = vmax_out_of_memory;
    if (error) {
        free(b->p);
        return error;
    }
    *out = b->p;
    *size = b->n;
    return NULL;
}

/* The compact file in c read back, then written as output; c is freed. */
static const char *vmax_from_compact(unsigned kind, unsigned output, vmax_buf *c, uint8_t **out, size_t *size) {
    vmax_object o;
    vmax_buf b = {0, 0, 0};
    const char *error;
    if (output == VMAX_COMPACT_FILE) return vmax_finish_output(NULL, c, out, size);
    error = vmax_object_read_owned(c->p, c->n, kind, &o);
    memset(c, 0, sizeof *c);
    if (!error) {
        error = vmax_encode_object(&o, output, &b);
    }
    return vmax_finish_output(error, &b, out, size);
}

static const char *vmax_write_object(unsigned kind, const uint8_t *metadata, size_t metadata_size,
                                     const vmax_snapshot *snapshots, size_t count, unsigned output, uint8_t **out,
                                     size_t *size) {
    vmax_buf c = {0, 0, 0};
    const char *error = NULL;
    *out = NULL;
    *size = 0;
    if (output < VMAX_ORIGINAL_FILE || output > VMAX_BINARY_PLIST) return "unknown output encoding";
    if (count && !snapshots) return "missing snapshots";
    if (kind == VMAX_CONTENTS) {
        vmax_value *root;
        void *owner;
        if (!metadata || metadata_size < 8 || memcmp(metadata, "bplist00", 8)) return "expected binary object metadata";
        if (metadata_size > VMAX_LIMIT) return "metadata exceeds 1 GiB";
        if ((error = vmax_plist_read(metadata, metadata_size, &root, &owner))) return error;
        if (root->type != VMAX_DICT) error = "object metadata is not a dictionary";
        vmax_owner_free(owner);
        if (error) return error;
    }
    if ((error = vmax_write_compact(kind, kind == VMAX_CONTENTS ? metadata : NULL, metadata_size, snapshots, count, &c))) {
        free(c.p);
        return error;
    }
    return vmax_from_compact(kind, output, &c, out, size);
}

const char *vmax_write_contents(const uint8_t *metadata, size_t metadata_size, const vmax_snapshot *snapshots,
                                size_t count, unsigned output, uint8_t **out, size_t *size) {
    return vmax_write_object(VMAX_CONTENTS, metadata, metadata_size, snapshots, count, output, out, size);
}

const char *vmax_write_history(const vmax_snapshot *snapshots, size_t count, unsigned output, uint8_t **out,
                               size_t *size) {
    return vmax_write_object(VMAX_HISTORY, NULL, 0, snapshots, count, output, out, size);
}

/* convert */
const char *vmax_convert_object(unsigned kind, unsigned output, const uint8_t *data, size_t size, uint8_t **out,
                                size_t *out_size) {
    vmax_object o;
    vmax_buf c = {0, 0, 0};
    uint8_t *meta = NULL;
    size_t meta_size = 0;
    uint64_t inflated;
    const char *error;
    *out = NULL;
    *out_size = 0;
    if (output < VMAX_ORIGINAL_FILE || output > VMAX_BINARY_PLIST) return "unknown output encoding";
    if (size >= 4 && !memcmp(data, "VXC\032", 4) && output == VMAX_COMPACT_FILE) {
        uint8_t *scratch = (uint8_t *)malloc(2 * VMAX_CHUNK_VOXELS);
        if (!scratch) return vmax_out_of_memory;
        if (!(error = vmax_object_load(data, size, kind, &o, UINT64_MAX, VMAX_LIMIT, &inflated, NULL, scratch, 1))) {
            vmax_object_free(&o);
            error = vmax_put(&c, data, size) ? NULL : vmax_out_of_memory;
        }
        free(scratch);
        return vmax_finish_output(error, &c, out, out_size);
    }
    if ((error = vmax_object_load(data, size, kind, &o, UINT64_MAX, VMAX_LIMIT, &inflated, NULL, NULL, 1))) return error;
    if (size >= 4 && !memcmp(data, "VXC\032", 4)) {
        error = vmax_encode_object(&o, output, &c);
        return vmax_finish_output(error, &c, out, out_size);
    }
    if (kind == VMAX_CONTENTS && !o.metadata_bytes) error = vmax_plist_dumps(o.metadata, NULL, &meta, &meta_size);
    if (!error)
        error = vmax_write_compact(kind, kind != VMAX_CONTENTS ? NULL : meta ? meta : o.metadata_bytes,
                                   meta ? meta_size : o.metadata_size, o.snapshots, o.snapshot_count, &c);
    free(meta);
    vmax_object_free(&o);
    if (error) {
        free(c.p);
        return error;
    }
    return vmax_from_compact(kind, output, &c, out, out_size);
}

/* Scene conversion: lstat, readlink, symlink, openat, fdopendir and unlinkat are POSIX.1-2008. */
#if defined(VMAX_POSIX) && (defined(__APPLE__) || (defined(_POSIX_C_SOURCE) && _POSIX_C_SOURCE >= 200809L))

static char *vmax_join(const char *dir, const char *name) {
    size_t a = strlen(dir), b = strlen(name);
    char *path = (char *)malloc(a + b + 2);
    if (!path) return NULL;
    memcpy(path, dir, a);
    path[a] = '/';
    memcpy(path + a + 1, name, b + 1);
    return path;
}

/* Removes name in dir and all it holds, without allocating, so that it also cleans up after an allocation failure. */
static int vmax_remove_at(int dir, const char *name) {
    int fd, removed;
    DIR *d;
    struct dirent *e;
    if (!unlinkat(dir, name, 0)) return 1;
    if ((fd = openat(dir, name, O_RDONLY | O_DIRECTORY)) < 0) return 0;
    if (!(d = fdopendir(fd))) {
        close(fd);
        return 0;
    }
    do {
        removed = 0;
        rewinddir(d);
        while ((e = readdir(d)))
            if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) removed |= vmax_remove_at(fd, e->d_name);
    } while (removed);
    closedir(d);
    return !unlinkat(dir, name, AT_REMOVEDIR);
}

static int vmax_digits_between(const char *s, size_t n) {
    size_t i;
    for (i = 0; i < n; ++i)
        if (s[i] < '0' || s[i] > '9') return 0;
    return 1;
}

/* _SCENE_OBJECT_FILE: 1 contents, 2 history, 3 scndata, 0 any other name. */
static int vmax_scene_object_file(const char *name) {
    size_t n = strlen(name);
    const char *dot;
    if (n > 8 && !strncmp(name, "contents", 8)) {
        if (!(dot = strchr(name + 8, '.')) || !vmax_digits_between(name + 8, (size_t)(dot - name - 8))) return 0;
        if (!strcmp(dot, ".vmaxb") || !strcmp(dot, ".selection.vmaxb")) return 1;
        return !strcmp(dot, ".scndata") ? 3 : 0;
    }
    if (n > 7 && !strncmp(name, "history", 7) && (dot = strchr(name + 7, '.')) &&
        vmax_digits_between(name + 7, (size_t)(dot - name - 7)) && !strcmp(dot, ".vmaxhvsb"))
        return 2;
    return 0;
}

/* _scene_version: scene.json with only the digits of v changed, into out (empty when unchanged). */
static const char *vmax_scene_version(const uint8_t *manifest, size_t size, unsigned output, vmax_buf *out) {
    vmax_arena a = {0, 0};
    vmax_value *root;
    const vmax_value *v = NULL;
    const char *error = vmax_json_parse(manifest, size, &a, &root);
    int64_t version = -1, target;
    char digit;
    if (!error) {
        v = vmax_dict_get(root, "v");
        if (!vmax_is(v, VMAX_INT) || v->width != 8 || (int64_t)v->u < 0 || (int64_t)v->u > 6)
            error = "scene version is not 0 to 6";
        else version = (int64_t)v->u;
    }
    if (!error && output == VMAX_COMPACT_FILE && version < 3)
        error = "a scene below version 3 does not convert to the compact encoding";
    target = output == VMAX_COMPACT_FILE ? 6 : version == 6 ? 5 : version;
    if (!error && target != version) {
        size_t at = (size_t)(v->s - manifest);
        digit = (char)('0' + target);
        if (!vmax_put(out, manifest, at) || !vmax_putc(out, digit) ||
            !vmax_put(out, manifest + at + v->n, size - at - v->n))
            error = vmax_out_of_memory;
    }
    vmax_arena_free(&a);
    return error;
}

/* _scene_file: the object file at path, converted or copied to target. */
static const char *vmax_scene_file(const char *path, int kind, unsigned output, const char *target) {
    uint8_t *data, *out = NULL;
    size_t size, out_size;
    const char *error = NULL;
    int r = vmax_read_file(path, &data, &size), compact;
    if (r) return r < 0 ? "cannot read an object file" : "an object file is not a regular file";
    compact = size >= 4 && !memcmp(data, "VXC\032", 4);
    if (size && (output == VMAX_COMPACT_FILE || compact)) {
        if (kind == 3 && !compact) {
            vmax_buf b = {0, 0, 0};
            size_t end, i;
            kind = 0;
            if (size >= 3 && !memcmp(data, "bvx", 3) && !vmax_lzfse_to(data, size, &b, VMAX_LIMIT, &end)) {
                kind = 1;
                for (i = 0; b.n >= 15 && i <= b.n - 15 && kind; ++i)
                    if (!memcmp(b.p + i, "NSKeyedArchiver", 15)) kind = 0;
                if (kind && (b.n < 8 || memcmp(b.p, "bplist00", 8))) error = "expected binary plist";
            }
            free(b.p);
        }
        if (!error && kind) error = vmax_convert_object(kind == 2 ? VMAX_HISTORY : VMAX_CONTENTS, output, data, size,
                                                        &out, &out_size);
    }
    if (!error && vmax_write_file(target, out ? out : data, out ? out_size : size)) error = "cannot write a scene file";
    free(data);
    free(out);
    return error;
}

static int vmax_name_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* The directory from into the new directory to; top converts object files and writes manifest as scene.json. Every
 * file must be a regular file once links are followed; a link to a directory, and a directory with an object file's
 * name, are refused. */
static const char *vmax_scene_copy(const char *from, const char *to, int top, unsigned output, const vmax_buf *manifest,
                                   const uint8_t *scene, size_t scene_size) {
    DIR *d;
    struct dirent *e;
    char **names = NULL;
    size_t count = 0, cap = 0, i;
    const char *error = NULL;
    if (mkdir(to, 0777)) return "cannot create a scene directory";
    if (!(d = opendir(from))) return "cannot list a scene directory";
    while (!error) {
        char **grown;
        errno = 0;
        if (!(e = readdir(d))) {
            if (errno) error = "cannot list a scene directory";
            break;
        }
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (count == cap) {
            cap = cap ? 2 * cap : 64;
            if (!(grown = (char **)realloc(names, cap * sizeof *names))) {
                error = vmax_out_of_memory;
                break;
            }
            names = grown;
        }
        if (!(names[count] = (char *)malloc(strlen(e->d_name) + 1))) error = vmax_out_of_memory;
        else strcpy(names[count++], e->d_name);
    }
    closedir(d);
    if (!error) qsort(names, count, sizeof *names, vmax_name_cmp);
    for (i = 0; i < count && !error; ++i) {
        char *source = vmax_join(from, names[i]), *target = vmax_join(to, names[i]);
        struct stat st;
        int kind = top ? vmax_scene_object_file(names[i]) : 0;
        if (!source || !target) error = vmax_out_of_memory;
        else if (top && !strcmp(names[i], "scene.json")) {
            if (vmax_write_file(target, manifest->n ? manifest->p : scene, manifest->n ? manifest->n : scene_size))
                error = "cannot write scene.json";
        } else if (!stat(source, &st) && S_ISDIR(st.st_mode)) {
            if (kind) error = "an object file is a directory";
            else if (lstat(source, &st) || !S_ISDIR(st.st_mode)) error = "a scene entry is a link to a directory";
            else error = vmax_scene_copy(source, target, 0, output, manifest, scene, scene_size);
        } else if (kind) error = vmax_scene_file(source, kind, output, target);
        else {
            uint8_t *data;
            size_t size;
            int r = vmax_read_file(source, &data, &size);
            if (r) error = r < 0 ? "cannot read a scene file" : "a scene file is not a regular file";
            else {
                if (vmax_write_file(target, data, size)) error = "cannot write a scene file";
                free(data);
            }
        }
        free(source);
        free(target);
    }
    for (i = 0; i < count; ++i) free(names[i]);
    free(names);
    return error;
}

const char *vmax_convert_scene(unsigned output, const char *in_dir, const char *out_dir) {
    struct stat st;
    uint8_t *scene = NULL;
    size_t scene_size, n = strlen(out_dir), base;
    vmax_buf manifest = {0, 0, 0};
    char *json = NULL, *staging = NULL, *staged = NULL;
    const char *error = NULL;
    if (output != VMAX_COMPACT_FILE && output != VMAX_ORIGINAL_FILE) return "unknown scene encoding";
    if (stat(in_dir, &st) || !S_ISDIR(st.st_mode)) return "not a scene directory";
    while (n > 1 && out_dir[n - 1] == '/') --n;
    for (base = n; base && out_dir[base - 1] != '/'; --base) continue;
    if (base == n || !lstat(out_dir, &st)) return "the output already exists or has no name";
    if (!(json = vmax_join(in_dir, "scene.json"))) return vmax_out_of_memory;
    if (vmax_read_file(json, &scene, &scene_size)) error = "cannot read scene.json";
    else if (!(error = vmax_scene_version(scene, scene_size, output, &manifest))) {
        if (!(staging = (char *)malloc(n + 48)) || !(staged = (char *)malloc(2 * n + 64))) error = vmax_out_of_memory;
        else {
            unsigned attempt;
            for (attempt = 0; attempt < 100; ++attempt) {
                snprintf(staging, n + 48, "%.*s.%.*s.%ld.%u", (int)base, out_dir, (int)(n - base), out_dir + base, (long)getpid(),
                        attempt);
                if (!mkdir(staging, 0700)) break;
            }
            if (attempt == 100) {
                free(staging);
                staging = NULL;
                error = "cannot create a staging directory";
            } else {
                snprintf(staged, 2 * n + 64, "%s/%.*s", staging, (int)(n - base), out_dir + base);
                if (!(error = vmax_scene_copy(in_dir, staged, 1, output, &manifest, scene, scene_size)) &&
                    (!lstat(out_dir, &st) || rename(staged, out_dir)))
                    error = "cannot move the converted scene into place";
            }
        }
    }
    if (staging) vmax_remove_at(AT_FDCWD, staging);
    free(staging);
    free(staged);
    free(json);
    free(scene);
    free(manifest.p);
    return error;
}
#else
const char *vmax_convert_scene(unsigned output, const char *in_dir, const char *out_dir) {
    (void)output, (void)in_dir, (void)out_dir;
    return "scene conversion needs POSIX.1-2008: define _POSIX_C_SOURCE 200809L";
}
#endif
#endif
#endif

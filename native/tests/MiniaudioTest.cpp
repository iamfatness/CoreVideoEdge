#include "TestHarness.h"
#include "miniaudio.h"

namespace {
// Stereo f32 needs eight bytes per frame. This count used to wrap to eight bytes.
constexpr ma_uint32 oversized = (1u << 29) + 1;

TEST(Miniaudio, RejectsUnrepresentableRingSizes) {
  float storage[16]{};
  ma_pcm_rb ring{};
  for (auto result : {ma_pcm_rb_init(ma_format_f32, 2, oversized, storage, nullptr, &ring),
                      ma_pcm_rb_init_ex(ma_format_f32, 2, 8, 2, oversized, storage, nullptr, &ring)}) {
    EXPECT_EQ(result, MA_INVALID_ARGS);
  }
}

TEST(Miniaudio, BoundsRequestsWithoutWrapping) {
  float storage[16]{};
  ma_pcm_rb ring{};
  ASSERT_TRUE(ma_pcm_rb_init(ma_format_f32, 2, 8, storage, nullptr, &ring) == MA_SUCCESS);
  void* data = nullptr;
  ma_uint32 frames = oversized;
  EXPECT_EQ(ma_pcm_rb_acquire_write(&ring, &frames, &data), MA_SUCCESS);
  EXPECT_EQ(frames, 8u);
  EXPECT_EQ(ma_pcm_rb_commit_write(&ring, oversized), MA_INVALID_ARGS);
  EXPECT_EQ(ma_pcm_rb_seek_write(&ring, oversized), MA_INVALID_ARGS);
  EXPECT_EQ(ma_pcm_rb_available_read(&ring), 0u);
  ma_pcm_rb_reset(&ring);
  frames = 4;
  EXPECT_EQ(ma_pcm_rb_acquire_write(&ring, &frames, &data), MA_SUCCESS);
  EXPECT_EQ(frames, 4u);
  EXPECT_EQ(ma_pcm_rb_commit_write(&ring, frames), MA_SUCCESS);
  frames = oversized;
  EXPECT_EQ(ma_pcm_rb_acquire_read(&ring, &frames, &data), MA_SUCCESS);
  EXPECT_EQ(frames, 4u);
  EXPECT_EQ(ma_pcm_rb_commit_read(&ring, oversized), MA_INVALID_ARGS);
  EXPECT_EQ(ma_pcm_rb_seek_read(&ring, oversized), MA_INVALID_ARGS);
  EXPECT_EQ(ma_pcm_rb_available_read(&ring), 4u);
  ma_pcm_rb_uninit(&ring);
}
}  // namespace

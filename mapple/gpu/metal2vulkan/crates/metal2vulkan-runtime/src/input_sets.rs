//! Per-command-buffer input attachment descriptors, immutable until retirement.
//! Each pool serves 32 sets; at most eight retired pools stay idle for the next recording.
//! Reset runs on acquisition, while overflow destruction runs on the reaper.
use crate::counters::{Counters, Gauge};
use crate::device::{lock, Core};
use crate::error::{DrawKind, Error, Gap};
use crate::reaper::{Job, Native, Reaper};
use ash::vk;
use std::sync::Mutex;

const POOL_SETS: u32 = 32;
#[derive(Default)]
pub(crate) struct Sets {
    pools: Vec<vk::DescriptorPool>,
    next: u32,
}
impl Sets {
    /// A set-0 descriptor per dense binding, in the translator's binding order.
    pub(crate) fn take(
        &mut self,
        core: &Core,
        views: &[(vk::ImageView, vk::ImageLayout)],
    ) -> Result<vk::DescriptorSet, Error> {
        let count = core.arrays.input_count;
        if views.len() > count as usize {
            return Err(Error::Unsupported(Gap::Draw {
                kind: DrawKind::FetchedAttachment,
            }));
        }
        let pool = match self.pools.last() {
            Some(&pool) if self.next < POOL_SETS => pool,
            _ => {
                let pool =
                    core.input_pools
                        .take(&core.device, count, &core.counters, &core.reaper)?;
                self.pools.push(pool);
                self.next = 0;
                pool
            }
        };
        let layouts = [core.arrays.set_layouts()[0]];
        let info = vk::DescriptorSetAllocateInfo::default()
            .descriptor_pool(pool)
            .set_layouts(&layouts);
        // SAFETY: this command buffer alone allocates from its pools; the layout matches their type.
        let set = unsafe { core.device.allocate_descriptor_sets(&info) }
            .map_err(Error::vulkan("vkAllocateDescriptorSets"))?[0];
        self.next += 1;
        let images: Vec<_> = views
            .iter()
            .map(|&(view, layout)| {
                vk::DescriptorImageInfo::default()
                    .image_view(view)
                    .image_layout(layout)
            })
            .collect();
        let writes: Vec<_> = images
            .iter()
            .enumerate()
            .map(|(binding, image)| {
                vk::WriteDescriptorSet::default()
                    .dst_set(set)
                    .dst_binding(binding as u32)
                    .descriptor_type(vk::DescriptorType::INPUT_ATTACHMENT)
                    .image_info(std::slice::from_ref(image))
            })
            .collect();
        // SAFETY: no recorded command uses the new set. Only statically used bindings are written.
        unsafe { core.device.update_descriptor_sets(&writes, &[]) };
        Ok(set)
    }
    /// All recorded uses retired, or recording was abandoned without submission.
    pub(crate) fn destroy(self, core: &Core) {
        for pool in self.pools {
            core.input_pools
                .give_back(pool, &core.counters, &core.reaper);
        }
    }
}

const IDLE_POOLS: usize = 8;
#[derive(Default)]
pub(crate) struct Pools {
    idle: Mutex<Vec<vk::DescriptorPool>>,
}
impl Pools {
    fn take(
        &self,
        device: &ash::Device,
        count: u32,
        counters: &Counters,
        reaper: &Reaper,
    ) -> Result<vk::DescriptorPool, Error> {
        let idle = lock(&self.idle).pop();
        if let Some(pool) = idle {
            // SAFETY: only completed or abandoned recordings return a pool. This caller owns it
            // exclusively; no pending work uses any of its sets.
            if let Err(error) =
                unsafe { device.reset_descriptor_pool(pool, vk::DescriptorPoolResetFlags::empty()) }
            {
                reaper.give(Job::Native(Native::InputPool(pool, counters.clone())));
                return Err(Error::vulkan("vkResetDescriptorPool")(error));
            }
            return Ok(pool);
        }
        let sizes = [vk::DescriptorPoolSize {
            ty: vk::DescriptorType::INPUT_ATTACHMENT,
            descriptor_count: count * POOL_SETS,
        }];
        let info = vk::DescriptorPoolCreateInfo::default()
            .max_sets(POOL_SETS)
            .pool_sizes(&sizes);
        // SAFETY: count is bounded by the device's input descriptor limits and Metal's 8 colors.
        let pool = unsafe { device.create_descriptor_pool(&info, None) }
            .map_err(Error::vulkan("vkCreateDescriptorPool"))?;
        counters.rise(Gauge::InputDescriptorPools);
        Ok(pool)
    }

    fn give_back(&self, pool: vk::DescriptorPool, counters: &Counters, reaper: &Reaper) {
        let mut idle = lock(&self.idle);
        if idle.len() < IDLE_POOLS {
            idle.push(pool);
        } else {
            drop(idle);
            reaper.give(Job::Native(Native::InputPool(pool, counters.clone())));
        }
    }

    /// The device is idle and no recording can acquire a pool again.
    pub(crate) fn clear(&mut self, counters: &Counters, reaper: &Reaper) {
        for pool in self
            .idle
            .get_mut()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .drain(..)
        {
            reaper.give(Job::Native(Native::InputPool(pool, counters.clone())));
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use ash::vk::Handle;
    use std::ffi::c_void;
    use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering::SeqCst};
    static MADE: AtomicUsize = AtomicUsize::new(0);
    static FREED: AtomicUsize = AtomicUsize::new(0);
    static RESET: AtomicUsize = AtomicUsize::new(0);
    static FAIL: AtomicBool = AtomicBool::new(false);
    unsafe extern "system" fn make(
        _: vk::Device,
        _: *const vk::DescriptorPoolCreateInfo<'_>,
        _: *const vk::AllocationCallbacks<'_>,
        out: *mut vk::DescriptorPool,
    ) -> vk::Result {
        let n = MADE.fetch_add(1, SeqCst) + 1;
        // SAFETY: ash supplies the output slot for this successful creation.
        unsafe { out.write(vk::DescriptorPool::from_raw(n as u64)) };
        vk::Result::SUCCESS
    }
    unsafe extern "system" fn reset(
        _: vk::Device,
        _: vk::DescriptorPool,
        _: vk::DescriptorPoolResetFlags,
    ) -> vk::Result {
        RESET.fetch_add(1, SeqCst);
        if FAIL.load(SeqCst) {
            vk::Result::ERROR_DEVICE_LOST
        } else {
            vk::Result::SUCCESS
        }
    }
    unsafe extern "system" fn free(
        _: vk::Device,
        _: vk::DescriptorPool,
        _: *const vk::AllocationCallbacks<'_>,
    ) {
        FREED.fetch_add(1, SeqCst);
    }

    #[test]
    fn pools_are_bounded_reused_and_destroyed_only_by_the_reaper() {
        // SAFETY: only these three matching entry points are used.
        let device = unsafe {
            ash::Device::load_with(
                |name| match name.to_bytes() {
                    b"vkCreateDescriptorPool" => make as *const c_void,
                    b"vkResetDescriptorPool" => reset as *const c_void,
                    b"vkDestroyDescriptorPool" => free as *const c_void,
                    _ => std::ptr::null(),
                },
                vk::Device::from_raw(1),
            )
        };
        let counters = Counters::new();
        let reaper = Reaper::new();
        let mut pools = Pools::default();
        let in_flight: Vec<_> = (0..IDLE_POOLS + 9)
            .map(|_| pools.take(&device, 8, &counters, &reaper).unwrap())
            .collect();
        assert_eq!(MADE.load(SeqCst), IDLE_POOLS + 9);
        for pool in in_flight {
            pools.give_back(pool, &counters, &reaper);
        }
        assert_eq!(lock(&pools.idle).len(), IDLE_POOLS);
        assert_eq!(FREED.load(SeqCst), 0);
        assert_eq!(RESET.load(SeqCst), 0);
        reaper.drain_native(&device);
        assert_eq!(FREED.load(SeqCst), 9);
        for _ in 0..200 {
            let pool = pools.take(&device, 8, &counters, &reaper).unwrap();
            pools.give_back(pool, &counters, &reaper);
            assert_eq!(counters.gauges().input_descriptor_pools, IDLE_POOLS as u64);
        }
        assert_eq!(MADE.load(SeqCst), IDLE_POOLS + 9);
        assert_eq!(RESET.load(SeqCst), 200);
        FAIL.store(true, SeqCst);
        assert!(pools.take(&device, 8, &counters, &reaper).is_err());
        assert_eq!(FREED.load(SeqCst), 9);
        reaper.drain_native(&device);
        assert_eq!(FREED.load(SeqCst), 10);
        pools.clear(&counters, &reaper);
        reaper.drain_native(&device);
        assert_eq!(FREED.load(SeqCst), MADE.load(SeqCst));
        assert_eq!(counters.gauges().input_descriptor_pools, 0);
    }
}

// Standalone host test of the same GlobalAlloc methods used by the target.
// A fault-injecting C-ABI boundary accepts exactly one allocation. It records
// the matching Layout for System, whose free operation requires that layout.
mod allocator { include!(env!("SG27_ALLOCATOR_SOURCE")); }
use std::alloc::{GlobalAlloc, Layout, System};
use std::sync::atomic::{AtomicUsize, Ordering};

static FREES: AtomicUsize = AtomicUsize::new(0);

#[unsafe(no_mangle)]
unsafe extern "C" fn lab_alloc(size: usize, align: usize) -> *mut u8 {
    if size != 64 || align != 64 {
        return std::ptr::null_mut();
    }
    unsafe { System.alloc(Layout::from_size_align(64, 64).unwrap()) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn heap_caps_free(p: *mut u8) {
    FREES.fetch_add(1, Ordering::SeqCst);
    unsafe { System.dealloc(p, Layout::from_size_align(64, 64).unwrap()) }
}

#[test]
fn failed_realloc_preserves_aligned_zeroed_original() {
    let heap = allocator::CapabilityHeap;
    let layout = Layout::from_size_align(64, 64).unwrap();
    unsafe {
        let p = heap.alloc_zeroed(layout);
        assert!(!p.is_null());
        assert_eq!(p as usize % 64, 0);
        let bytes = std::slice::from_raw_parts_mut(p, 64);
        assert!(bytes.iter().all(|&b| b == 0));
        bytes.fill(27);
        assert!(heap.realloc(p, layout, 2048).is_null());
        assert_eq!(FREES.load(Ordering::SeqCst), 0);
        assert!(std::slice::from_raw_parts(p, 64).iter().all(|&b| b == 27));
        heap.dealloc(p, layout);
        assert_eq!(FREES.load(Ordering::SeqCst), 1);
    }
}

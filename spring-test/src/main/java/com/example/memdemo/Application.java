package com.example.memdemo;

import org.springframework.boot.SpringApplication;
import org.springframework.boot.autoconfigure.SpringBootApplication;
import org.springframework.boot.context.event.ApplicationReadyEvent;
import org.springframework.context.event.EventListener;
import java.lang.management.*;
import java.util.*;
import java.util.concurrent.TimeUnit;

@SpringBootApplication
public class Application {
    public static void main(String[] args) { SpringApplication.run(Application.class, args); }

    private final List<byte[]> keep = new ArrayList<>();

    @EventListener(ApplicationReadyEvent.class)
    public void startCyclesAfterReady() {
        new Thread(() -> {
            try {
                final int allocMb = Integer.parseInt(System.getenv().getOrDefault("ALLOC_MB", "10"));
                final int sleepSeconds = Integer.parseInt(System.getenv().getOrDefault("SLEEP_SECONDS", "300"));
                final int allocIntervalSeconds = Integer.parseInt(System.getenv().getOrDefault("ALLOC_INTERVAL_SECONDS", "10"));

                // First: let the server come up and be Ready
                System.out.printf("App ready. Sleeping %ds before first allocation...%n", sleepSeconds);
                TimeUnit.SECONDS.sleep(sleepSeconds);

                final int chunk = 1 * 1024 * 1024; // 1 MiB
                int cycleCount = 0;
                while (true) {
                    cycleCount++;
                    System.out.printf("=== Memory Allocation Cycle %d ===%n", cycleCount);
                    logHeap("Before allocation cycle");
                    
                    // Allocate 10MB every 10 seconds for easy monitoring observation
                    for (int i = 0; i < allocMb; i++) {
                        byte[] block = new byte[chunk];
                        block[0] = 1; block[chunk - 1] = 1; // touch pages
                        keep.add(block);
                    }
                    
                    System.out.printf("  Allocated %d MiB (total retained: %d MiB)%n", 
                            allocMb, keep.size());
                    logHeap("  After allocation");
                    
                    // Sleep for the interval before next allocation
                    TimeUnit.SECONDS.sleep(allocIntervalSeconds);
                    
                    System.out.printf("Completed allocation of ~%d MiB (total retained ~%d MiB). Sleeping %d s...%n",
                            allocMb, keep.size(), sleepSeconds);
                    logHeap("After allocation cycle");
                    
                    // Checksum to prevent optimization
                    long sum = 0; for (byte[] b : keep) sum += b[0];
                    System.out.println("Checksum: " + sum);
                    
                    // Long sleep between cycles
                    TimeUnit.SECONDS.sleep(sleepSeconds);
                }
            } catch (InterruptedException ignored) { }
        }, "hogger").start();
    }

    private static void logHeap(String when) {
        MemoryMXBean mx = ManagementFactory.getMemoryMXBean();
        MemoryUsage heap = mx.getHeapMemoryUsage();
        System.out.printf("%s -- used=%dMiB committed=%dMiB max=%dMiB%n",
                when, heap.getUsed()/(1024*1024), heap.getCommitted()/(1024*1024), heap.getMax()/(1024*1024));
    }
}

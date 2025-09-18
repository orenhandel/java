package com.example.webapp;

import org.springframework.boot.SpringApplication;
import org.springframework.boot.autoconfigure.SpringBootApplication;
import org.springframework.boot.context.event.ApplicationReadyEvent;
import org.springframework.context.event.EventListener;
import org.springframework.scheduling.annotation.EnableScheduling;
import org.springframework.scheduling.annotation.Scheduled;
import org.springframework.stereotype.Component;

import java.util.Random;
import java.util.concurrent.atomic.AtomicLong;

@SpringBootApplication
@EnableScheduling
public class Application {
    public static void main(String[] args) {
        SpringApplication.run(Application.class, args);
    }
}

@Component
class BackgroundProcessor {
    
    private final AtomicLong requestCounter = new AtomicLong(0);
    private final AtomicLong processedItems = new AtomicLong(0);
    private final Random random = new Random();
    
    @EventListener(ApplicationReadyEvent.class)
    public void onReady() {
        System.out.println("Spring Web Application started and ready!");
        System.out.println("Background processing will simulate regular workload patterns");
    }
    
    // Simulate regular background processing every 30 seconds
    @Scheduled(fixedRate = 30000)
    public void processRegularWork() {
        long start = System.currentTimeMillis();
        
        // Simulate some CPU work (sorting, calculations)
        int[] data = new int[1000];
        for (int i = 0; i < data.length; i++) {
            data[i] = random.nextInt(10000);
        }
        
        // Simple bubble sort to create CPU usage
        for (int i = 0; i < data.length - 1; i++) {
            for (int j = 0; j < data.length - i - 1; j++) {
                if (data[j] > data[j + 1]) {
                    int temp = data[j];
                    data[j] = data[j + 1];
                    data[j + 1] = temp;
                }
            }
        }
        
        long duration = System.currentTimeMillis() - start;
        long processed = processedItems.incrementAndGet();
        
        System.out.printf("Background task #%d completed in %dms (sorted %d items)%n", 
                processed, duration, data.length);
    }
    
    // Simulate periodic memory cleanup
    @Scheduled(fixedRate = 120000) // Every 2 minutes
    public void performCleanup() {
        System.gc(); // Suggest garbage collection
        System.out.println("Performed maintenance cleanup");
    }
    
    // Log application health every minute
    @Scheduled(fixedRate = 60000)
    public void logHealth() {
        Runtime runtime = Runtime.getRuntime();
        long total = runtime.totalMemory();
        long free = runtime.freeMemory();
        long used = total - free;
        long max = runtime.maxMemory();
        
        System.out.printf("Health: Memory used=%dMB, free=%dMB, max=%dMB, requests=%d%n",
                used / (1024 * 1024), free / (1024 * 1024), max / (1024 * 1024),
                requestCounter.get());
    }
    
    public AtomicLong getRequestCounter() {
        return requestCounter;
    }
}
